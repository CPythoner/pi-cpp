#include "ai/anthropic_messages.hpp"
#include "ai/openai_request.hpp"
#include <pi/coding-agent/config.hpp>
#include <pi/coding-agent/model_catalog.hpp>

#include <iostream>

int main(int argc, char** argv) {
    using namespace pi::ai;
    using namespace pi::coding_agent;
    using Json = nlohmann::json;
    Context context;
    context.systemPrompt = "system";
    context.messages.emplace_back(UserMessage{"hello", 1});
    context.tools.push_back({"read", "Read", Json{{"type", "object"}, {"properties", Json::object()},
                                                   {"required", Json::array()}}});
    StreamOptions options;
    options.temperature = 0.25;
    options.maxTokens = 4096;
    if (argc == 1) {
        for (const auto& row : builtinModels()) {
            const auto& m = row.model;
            Json body;
            if (m.api == "openai-completions")
                body = pi::ai::detail::buildOpenAiChatCompletionsRequest(m, context, options);
            else if (m.api == "anthropic-messages")
                body = pi::ai::detail::buildAnthropicRequest(m, context, options);
            else continue;
            std::cout << Json::array({m.provider, m.id, body}).dump() << '\n';
        }
        return 0;
    }
    options.timeout = std::chrono::seconds(5);
    options.inference.sessionId = "session-123";
    for (int i = 1; i < argc; ++i) {
        const std::string id = argv[i];
        const auto cfg = loadModelConfig(".", ModelSelection{"local", id});
        options.apiKey = cfg.getApiKey("local");
        const bool enabled = id.find("-on") != std::string::npos;
        options.inference.cacheRetention = enabled ? CacheRetention::Long : CacheRetention::None;
        options.inference.thinkingEnabled = enabled;
        options.inference.reasoningEffort = enabled ? std::optional<std::string>("high") : std::nullopt;
        const auto result = cfg.streamFn(cfg.model, context, options).result();
        if (result.stopReason != StopReason::Stop) {
            std::cerr << id << ": " << result.errorMessage.value_or("unexpected response") << '\n';
            return 1;
        }
    }
}
