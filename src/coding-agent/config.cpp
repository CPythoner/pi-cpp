#include <pi/coding-agent/config.hpp>
#include <pi/ai/anthropic_messages.hpp>
#include <pi/ai/openai_compatible.hpp>

#include "workspace.hpp"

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
        url.find_first_of("@?#\\") != std::string_view::npos ||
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

Catalog parseCatalog(const Json& doc) {
    fields(doc, {"providers"});
    if (!doc.contains("providers") || !doc.at("providers").is_object())
        throw Invalid("Missing providers");
    Catalog entries;
    for (const auto& item : doc.at("providers").items()) {
        const auto& provider = item.value();
        fields(provider, {"name", "baseUrl", "api", "apiKey", "models"});
        const auto url = text(provider, "baseUrl");
        validateEndpoint(url);
        const auto api = text(provider, "api");
        const auto variable = variableName(text(provider, "apiKey"));
        if (item.key().empty() || std::any_of(item.key().begin(), item.key().end(),
                [](unsigned char c) { return c <= 32 || c == 127; }) ||
            !provider.contains("models") || !provider.at("models").is_array() ||
            provider.at("models").empty())
            throw Invalid("Expected provider with models");
        for (const auto& def : provider.at("models")) {
            fields(def,
                   {"id", "name", "baseUrl", "api", "reasoning", "input", "contextWindow", "maxTokens", "cost"});
            ai::Model model;
            model.provider = item.key();
            model.id = text(def, "id");
            if (model.id.empty()) throw Invalid("Missing model id");
            model.name = text(def, "name", model.id);
            model.baseUrl = text(def, "baseUrl", url);
            validateEndpoint(model.baseUrl);
            model.api = text(def, "api", api);
            if (model.api != "openai-completions" && model.api != "anthropic-messages")
                throw Invalid("Unsupported model API");
            model.contextWindow = limit(def, "contextWindow", 128000);
            model.maxTokens = limit(def, "maxTokens", 16384);
            if (def.contains("cost")) {
                const auto& cost = def.at("cost");
                fields(cost, {"input", "output", "cacheRead", "cacheWrite"});
                model.cost = {price(cost, "input"), price(cost, "output"),
                              price(cost, "cacheRead"), price(cost, "cacheWrite")};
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
            const Key key{model.provider, model.id};
            if (!entries.emplace(key, Entry{std::move(model), variable}).second)
                throw Invalid("Duplicate model id for provider");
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
