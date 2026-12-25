#include <pi/coding-agent/model_catalog.hpp>
#include <pi/coding-agent/config.hpp>
#include <pi/ai/anthropic_messages.hpp>
#include <pi/ai/openai_compatible.hpp>

#include "workspace.hpp"
#include "model_compat.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <string_view>

namespace pi::coding_agent {
namespace {
using Json = nlohmann::json;
using Invalid = std::invalid_argument;

Json parse(const std::string& data, const char* file) {
    // Reject duplicate JSON keys before the DOM can silently overwrite them.
    std::vector<std::set<std::string>> keys;
    auto check = [&](int depth, Json::parse_event_t event, Json& value) {
        if (depth > 32) throw Invalid("Configuration nesting limit exceeded");
        if (event == Json::parse_event_t::object_start) keys.emplace_back();
        if (event == Json::parse_event_t::object_end) keys.pop_back();
        if (event == Json::parse_event_t::key && !keys.back().insert(value.get<std::string>()).second)
            throw Invalid("Duplicate configuration key");
        return true;
    };
    auto result = Json::parse(data, check, false);
    if (!result.is_object()) throw Invalid(std::string("Invalid ") + file);
    return result;
}

void fields(const Json& object, std::initializer_list<const char*> allowed) {
    if (!object.is_object()) throw Invalid("Expected a model configuration object");
    for (const auto& item : object.items()) {
        if (std::find(allowed.begin(), allowed.end(), item.key()) == allowed.end())
            throw Invalid("Unsupported models.json field");
    }
}

std::string text(const Json& object, const char* key, std::string fallback = {}) {
    if (!object.contains(key)) return fallback;
    const auto& value = object.at(key);
    if (!value.is_string()) throw Invalid(std::string("Expected a string for ") + key);
    const auto& s = value.get_ref<const std::string&>();
    if (s.empty() || s.front() == ' ' || s.back() == ' ' ||
        std::any_of(s.begin(), s.end(), [](unsigned char c) { return c < 32 || c == 127; }))
        throw Invalid(std::string("Invalid value for ") + key);
    return s;
}

std::int64_t limit(const Json& model, const char* key, std::int64_t fallback) {
    if (!model.contains(key)) return fallback;
    const auto& n = model.at(key);
    if (!n.is_number_unsigned() || n.get<std::uint64_t>() == 0 ||
        n.get<std::uint64_t>() > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
        throw Invalid(std::string("Expected a positive integer for ") + key);
    return n.get<std::int64_t>();
}

bool alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
bool digit(char c) { return c >= '0' && c <= '9'; }

void validateEndpoint(std::string_view url) {
    const bool https = url.substr(0, 8) == "https://";
    if ((!https && url.substr(0, 7) != "http://") ||
        url.find_first_of("@?#{}\\") != std::string_view::npos ||
        std::any_of(url.begin(), url.end(), [](unsigned char c) { return c <= 32 || c >= 127; }))
        throw Invalid("Invalid baseUrl");
    url.remove_prefix(https ? 8 : 7);
    const auto authority = url.substr(0, url.find('/'));
    const auto split = authority.substr(0, 5) == "[::1]" ? 5 : authority.find(':');
    const auto host = authority.substr(0, split);
    if (host.empty() || (host != "[::1]" && !std::all_of(host.begin(), host.end(), [](char c) {
                             return alpha(c) || digit(c) || c == '.' || c == '-';
                         })))
        throw Invalid("Invalid baseUrl host");
    if (!https && host != "localhost" && host != "127.0.0.1" && host != "[::1]")
        throw Invalid("HTTP requires a loopback host");
    if (host.size() != authority.size()) {
        const auto suffix = authority.substr(host.size());
        unsigned port = 0;
        const auto end = suffix.data() + suffix.size();
        const auto parsed = std::from_chars(suffix.data() + 1, end, port);
        if (suffix.front() != ':' || parsed.ec != std::errc{} || parsed.ptr != end || !port ||
            port > 65535)
            throw Invalid("Invalid baseUrl port");
    }
}

std::string variableName(std::string ref) {
    if (ref.size() < 2 || ref.front() != '$') throw Invalid("Expected an API key environment reference");
    ref.erase(0, 1);
    if (ref.front() == '{' && ref.back() == '}') ref = ref.substr(1, ref.size() - 2);
    if (ref.empty() || digit(ref.front()) ||
        !std::all_of(ref.begin(), ref.end(), [](char c) { return alpha(c) || digit(c) || c == '_'; }))
        throw Invalid("Invalid API key environment reference");
    return ref;
}

std::string readKey(const std::string& variable) {
#ifdef _WIN32
    char* raw = nullptr;
    std::size_t size = 0;
    if (_dupenv_s(&raw, &size, variable.c_str()) != 0) throw Invalid("Cannot read API key");
    std::unique_ptr<char, decltype(&std::free)> owner(raw, &std::free);
#else
    const auto* raw = std::getenv(variable.c_str());
#endif
    if (!raw || !*raw) throw Invalid("Missing API key environment variable");
    std::string key(raw);
    if (std::any_of(key.begin(), key.end(), [](unsigned char c) { return c <= 32 || c >= 127; }))
        throw Invalid("Invalid API key");
    return key;
}

double price(const Json& cost, const char* key) {
    if (!cost.contains(key) || !cost.at(key).is_number()) throw Invalid("Expected numeric model pricing");
    const auto value = cost.at(key).get<double>();
    if (!std::isfinite(value) || value < 0) throw Invalid("Invalid model pricing");
    return value;
}

struct Entry {
    ai::Model model;
    std::string variable;
};
using Key = std::pair<std::string, std::string>;
using Catalog = std::map<Key, Entry>;

void applyMetadata(ai::Model& model, const Json& def, bool partialCost) {
    model.name = text(def, "name", model.name);
    model.contextWindow = limit(def, "contextWindow", model.contextWindow);
    model.maxTokens = limit(def, "maxTokens", model.maxTokens);
    if (def.contains("cost")) {
        const auto& cost = def.at("cost");
        fields(cost, {"input", "output", "cacheRead", "cacheWrite"});
        auto update = [&](const char* key, double& current) {
            if (!partialCost || cost.contains(key)) current = price(cost, key);
        };
        update("input", model.cost.input);
        update("output", model.cost.output);
        update("cacheRead", model.cost.cacheRead);
        update("cacheWrite", model.cost.cacheWrite);
    }
    if (def.contains("reasoning")) {
        if (!def.at("reasoning").is_boolean()) throw Invalid("Invalid reasoning flag");
        model.reasoning = def.at("reasoning").get<bool>();
    }
    if (def.contains("input")) {
        const auto& input = def.at("input");
        if (!input.is_array() || input.empty()) throw Invalid("Invalid model input");
        model.input.clear();
        for (const auto& kind : input) {
            if (kind == "text")
                model.input.push_back(ai::ModelInput::Text);
            else if (kind == "image")
                model.input.push_back(ai::ModelInput::Image);
            else
                throw Invalid("Invalid model input");
        }
    }
}

Catalog parseCatalog(const Json& doc) {
    fields(doc, {"providers"});
    if (!doc.contains("providers") || !doc.at("providers").is_object())
        throw Invalid("Missing providers");
    Catalog entries;
    for (const auto& item : doc.at("providers").items()) {
        const auto& provider = item.value();
        fields(provider, {"name", "baseUrl", "api", "apiKey", "models", "modelOverrides", "compat"});
        const auto url = text(provider, "baseUrl");
        if (!url.empty()) validateEndpoint(url);
        const auto api = text(provider, "api");
        const auto variable = variableName(text(provider, "apiKey"));
        if (item.key().empty() || std::any_of(item.key().begin(), item.key().end(),
                [](unsigned char c) { return c <= 32 || c == 127; }))
            throw Invalid("Invalid provider name");

        auto bind = [&](ai::Model model) {
            validateEndpoint(model.baseUrl);
            if (model.api != "openai-completions" && model.api != "anthropic-messages")
                throw Invalid("Unsupported model API");
            const Key key{model.provider, model.id};
            entries.insert_or_assign(key, Entry{std::move(model), variable});
        };

        // Import only explicitly named models. Never attach a provider's
        // environment variable to the whole upstream catalog.
        if (provider.contains("modelOverrides")) {
            const auto& overrides = provider.at("modelOverrides");
            if (!overrides.is_object() || overrides.empty()) throw Invalid("Expected model overrides");
            for (const auto& overrideItem : overrides.items()) {
                const auto* entry = findBuiltinModel(item.key(), overrideItem.key());
                if (!entry) throw Invalid("Unknown built-in model");
                const auto& def = overrideItem.value();
                fields(def, {"name", "reasoning", "input", "contextWindow", "maxTokens", "cost", "compat", "thinkingLevelMap"});
                auto model = entry->model;
                if (!url.empty()) model.baseUrl = url;
                applyMetadata(model, def, true);
                detail::applyModelCompat(model, provider);
                detail::applyModelCompat(model, def);
                bind(std::move(model));
            }
        } else if (!provider.contains("models")) {
            throw Invalid("Expected provider with models");
        }
        if (!provider.contains("models")) continue;
        const auto& models = provider.at("models");
        if (!models.is_array() || models.empty() || url.empty())
            throw Invalid("Expected custom models and provider baseUrl");
        std::set<std::string> customIds;
        for (const auto& def : models) {
            fields(def,
                   {"id", "name", "baseUrl", "api", "reasoning", "input", "contextWindow", "maxTokens", "cost", "compat", "thinkingLevelMap"});
            ai::Model model;
            model.provider = item.key();
            model.id = text(def, "id");
            if (model.id.empty()) throw Invalid("Missing model id");
            if (!customIds.insert(model.id).second) throw Invalid("Duplicate model id for provider");
            model.name = model.id;
            model.baseUrl = text(def, "baseUrl", url);
            model.api = text(def, "api", api);
            model.contextWindow = 128000;
            model.maxTokens = 16384;
            applyMetadata(model, def, false);
            detail::applyModelCompat(model, provider);
            detail::applyModelCompat(model, def);
            bind(std::move(model));
        }
    }
    if (entries.empty()) throw Invalid("Empty model catalog");
    return entries;
}

const Entry& selectModel(const Catalog& entries, const Json& settings,
                         const std::optional<ModelSelection>& selection) {
    const auto provider = text(settings, "defaultProvider");
    const auto model = text(settings, "defaultModel");
    if (provider.empty() != model.empty()) throw Invalid("Incomplete model defaults");
    if (!selection && provider.empty()) {
        if (entries.size() != 1) throw Invalid("Choose a model explicitly");
        return entries.begin()->second;
    }
    if (selection && selection->provider.empty()) {
        const Entry* match = nullptr;
        for (const auto& [key, entry] : entries) {
            if (selection->model != key.second && selection->model != key.first + "/" + key.second)
                continue;
            if (match) throw Invalid("Ambiguous model selection. Specify provider and model");
            match = &entry;
        }
        if (!match) throw Invalid("Unknown model selection");
        return *match;
    }
    const auto selected = selection ? Key{selection->provider, selection->model} : Key{provider, model};
    auto it = entries.find(selected);
    if (it == entries.end()) throw Invalid("Unknown model selection");
    return it->second;
}
} // namespace

agent::AgentLoopConfig loadModelConfig(const std::filesystem::path& directory,
                                       const std::optional<ModelSelection>& selection) {
    Workspace files(directory);
    auto entries = parseCatalog(parse(files.readText("models.json", {}), "models.json"));
    const auto raw = files.readTextIfPresent("settings.json", {});
    const auto settings = raw ? parse(*raw, "settings.json") : Json::object();
    const auto& selected = selectModel(entries, settings, selection);

    agent::AgentLoopConfig config;
    config.model = selected.model;
    config.getApiKey = [provider = selected.model.provider,
                        variable = selected.variable](const std::string& name) {
        if (name != provider) throw Invalid("Unexpected API key provider");
        return readKey(variable);
    };
    std::shared_ptr<ai::Provider> client;
    if (selected.model.api == "anthropic-messages")
        client = std::make_shared<ai::AnthropicMessagesProvider>();
    else
        client = std::make_shared<ai::OpenAICompatibleProvider>();
    config.streamFn =
        [bound = selected.model, client = std::move(client)](
            const ai::Model& model, const ai::Context& context, const ai::StreamOptions& options) {
            if (model.id != bound.id || model.provider != bound.provider || model.api != bound.api ||
                model.baseUrl != bound.baseUrl)
                throw Invalid("Configured model changed");
            auto request = options;
            request.followRedirects = false;
            request.includeProviderErrorDetails = false;
            return client->stream(bound, context, request);
        };
    return config;
}
} // namespace pi::coding_agent
