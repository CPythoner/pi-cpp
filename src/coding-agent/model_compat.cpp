#include "model_compat.hpp"

#include <algorithm>
#include <initializer_list>
#include <stdexcept>

namespace pi::coding_agent::detail {
namespace {
using Json = nlohmann::json;
using Flags = ai::ModelCompat;
using Keys = std::initializer_list<const char*>;

bool oneOf(const std::string& key, Keys keys) {
    return std::find(keys.begin(), keys.end(), key) != keys.end();
}

void require(bool ok) {
    if (!ok) throw std::invalid_argument("Invalid or unsupported model compatibility setting");
}

std::string choice(const Json& value, Keys choices) {
    require(value.is_string() && oneOf(value.get_ref<const std::string&>(), choices));
    return value.get<std::string>();
}

void checkRoute(const Json& object, bool gateway) {
    require(object.is_object());
    for (const auto& [key, v] : object.items()) {
        if (key == "only" || key == "order" ||
            (!gateway && (key == "ignore" || key == "quantizations"))) {
            require(v.is_array());
            for (const auto& item : v) require(item.is_string());
        } else if (gateway) {
            require(false);
        } else if (oneOf(key, {"allow_fallbacks", "require_parameters", "zdr", "enforce_distillable_text"})) {
            require(v.is_boolean());
        } else if (key == "data_collection") {
            choice(v, {"deny", "allow"});
        } else if (key == "sort") {
            if (v.is_string()) continue;
            require(v.is_object());
            for (const auto& [name, item] : v.items())
                require((name == "by" && item.is_string()) ||
                        (name == "partition" && (item.is_string() || item.is_null())));
        } else if (key == "max_price") {
            require(v.is_object());
            for (const auto& [name, item] : v.items())
                require(oneOf(name, {"prompt", "completion", "image", "audio", "request"}) &&
                        (item.is_number() || item.is_string()));
        } else if (key == "preferred_min_throughput" || key == "preferred_max_latency") {
            if (v.is_number()) continue;
            require(v.is_object());
            for (const auto& [name, item] : v.items())
                require(oneOf(name, {"p50", "p75", "p90", "p99"}) && item.is_number());
        } else {
            require(false);
        }
    }
}

void checkTemplate(const Json& object) {
    require(object.is_object());
    for (const auto& v : object) {
        if (v.is_primitive()) continue;
        require(v.is_object() && v.contains("$var"));
        choice(v.at("$var"), {"thinking.enabled", "thinking.effort"});
        for (const auto& [name, item] : v.items())
            require(name == "$var" || (name == "omitWhenOff" && item.is_boolean()));
    }
}

using Switches = std::map<std::string, bool Flags::*>;
const Switches openai{
    {"supportsStore", &Flags::supportsStore},
    {"supportsDeveloperRole", &Flags::supportsDeveloperRole},
    {"supportsReasoningEffort", &Flags::supportsReasoningEffort},
    {"supportsUsageInStreaming", &Flags::supportsUsageInStreaming},
    {"supportsStrictMode", &Flags::supportsStrictMode},
    {"requiresToolResultName", &Flags::requiresToolResultName},
    {"requiresAssistantAfterToolResult", &Flags::requiresAssistantAfterToolResult},
    {"requiresThinkingAsText", &Flags::requiresThinkingAsText},
    {"requiresReasoningContentOnAssistantMessages", &Flags::requiresReasoningContentOnAssistantMessages},
    {"zaiToolStream", &Flags::zaiToolStream},
};
const Switches anthropic{
    {"supportsEagerToolInputStreaming", &Flags::supportsEagerToolInputStreaming},
    {"supportsCacheControlOnTools", &Flags::supportsCacheControlOnTools},
    {"supportsTemperature", &Flags::supportsTemperature},
    {"allowEmptySignature", &Flags::allowEmptySignature},
    {"forceAdaptiveThinking", &Flags::forceAdaptiveThinking},
};
} // namespace

void applyModelCompat(ai::Model& model, const Json& layer) {
    if (layer.contains("thinkingLevelMap")) {
        const auto& levels = layer.at("thinkingLevelMap");
        require(levels.is_object());
        for (const auto& [key, v] : levels.items()) {
            require(oneOf(key, {"off", "minimal", "low", "medium", "high", "xhigh"}));
            require(v.is_string() || v.is_null());
            if (v.is_null()) model.thinkingLevelMap[key] = std::nullopt;
            else model.thinkingLevelMap[key] = v.get<std::string>();
        }
    }
    if (!layer.contains("compat")) return;
    const auto& settings = layer.at("compat");
    require(settings.is_object());
    const bool chat = model.api == "openai-completions";
    const auto& switches = chat ? openai : anthropic;
    auto& c = model.compat;
    for (const auto& [key, v] : settings.items()) {
        if (key == "supportsLongCacheRetention" || key == "sendSessionAffinityHeaders") {
            require(v.is_boolean());
            if (key == "supportsLongCacheRetention") c.supportsLongCacheRetention = v.get<bool>();
            else c.sendSessionAffinityHeaders = v.get<bool>();
        } else if (auto found = switches.find(key); found != switches.end()) {
            require(v.is_boolean());
            c.*(found->second) = v.get<bool>();
        } else if (chat && key == "maxTokensField") {
            c.maxTokensField = choice(v, {"max_tokens", "max_completion_tokens"});
        } else if (chat && key == "thinkingFormat") {
            c.thinkingFormat = choice(v, {"openai", "openrouter", "together", "deepseek", "zai", "qwen",
                                          "chat-template", "qwen-chat-template", "string-thinking", "ant-ling"});
        } else if (chat && key == "cacheControlFormat") {
            c.cacheControlFormat = choice(v, {"anthropic"});
        } else if (chat && key == "chatTemplateKwargs") {
            checkTemplate(v);
            c.chatTemplateKwargs.update(v);
        } else if (chat && (key == "openRouterRouting" || key == "vercelGatewayRouting")) {
            const bool gateway = key == "vercelGatewayRouting";
            checkRoute(v, gateway);
            (gateway ? c.vercelGatewayRouting : c.openRouterRouting).update(v);
        } else {
            require(false);
        }
    }
}

} // namespace pi::coding_agent::detail
