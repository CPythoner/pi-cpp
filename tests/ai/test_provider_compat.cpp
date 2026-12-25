#include <doctest/doctest.h>

#include "ai/anthropic_messages.hpp"
#include "ai/openai_request.hpp"

using namespace pi::ai;
using Json = nlohmann::json;

namespace {
Context conversation() {
    Context ctx;
    ctx.systemPrompt = "system";
    ctx.tools.push_back({"read", "Read", Json{{"type","object"}}});
    AssistantMessage message;
    message.model = "sample";
    message.content = {ThinkingContent{"one", "reasoning_content", false},
                       ThinkingContent{"two", {}, false}, TextContent{"answer", {}},
                       ToolCall{"id", "read", Json::object(), {}}};
    ctx.messages = {message, ToolResultMessage{"id", "read", {TextContent{"ok", {}}}, {}, false, 1},
                    UserMessage{std::string("again"), 2}};
    return ctx;
}
} // namespace

TEST_CASE("OpenAI defaults and explicit compatibility flags are independent") {
    Model m;
    m.id = "sample";
    m.reasoning = true;
    StreamOptions opt;
    opt.maxTokens = 17;
    const auto ctx = conversation();
    const auto base = detail::buildOpenAiChatCompletionsRequest(m, ctx, opt);
    CHECK(base.at("max_completion_tokens") == 17);
    CHECK(base.at("store") == false);
    CHECK(base.at("stream_options").at("include_usage") == true);
    CHECK(base["messages"][0]["role"] == "developer");
    CHECK_FALSE(base["messages"][2].contains("name"));
    CHECK(base["tools"][0]["function"]["strict"] == false);
    m.compat.supportsStore = false;
    m.compat.supportsStrictMode = false;
    m.compat.supportsUsageInStreaming = false;
    m.compat.supportsDeveloperRole = false;
    m.compat.requiresToolResultName = true;
    m.compat.requiresAssistantAfterToolResult = true;
    m.compat.requiresThinkingAsText = true;
    m.compat.requiresReasoningContentOnAssistantMessages = true;
    m.compat.zaiToolStream = true;
    m.compat.maxTokensField = "max_tokens";
    const auto wire = detail::buildOpenAiChatCompletionsRequest(m, ctx, opt);
    CHECK_FALSE(wire.contains("store"));
    CHECK_FALSE(wire.contains("max_completion_tokens"));
    CHECK_FALSE(wire.contains("stream_options"));
    CHECK_FALSE(wire["tools"][0]["function"].contains("strict"));
    CHECK(wire.at("tool_stream") == true);
    CHECK(wire.at("max_tokens") == 17);
    const auto& messages = wire.at("messages");
    REQUIRE(messages.size() == 5);
    CHECK(messages[0]["role"] == "system");
    CHECK(messages[1]["content"][0]["text"] == "one\n\ntwo");
    CHECK(messages[1]["content"][1]["text"] == "answer");
    CHECK(messages[1]["reasoning_content"] == "");
    CHECK(messages[2]["name"] == "read");
    CHECK(messages[3]["role"] == "assistant");
    CHECK(messages[4]["role"] == "user");
    auto noTools = ctx;
    noTools.tools.clear();
    const auto replay = detail::buildOpenAiChatCompletionsRequest(m, noTools, opt);
    CHECK(replay.at("tools") == Json::array());
    CHECK_FALSE(replay.contains("tool_stream"));
}

TEST_CASE("Anthropic flags select tool streaming, temperature, signatures and cache placement") {
    Model m;
    m.id = "sample";
    m.maxTokens = 2048;
    m.reasoning = true;
    const auto ctx = conversation();
    StreamOptions opt;
    opt.temperature = 0;
    const auto base = detail::buildAnthropicRequest(m, ctx, opt);
    CHECK(base.at("temperature") == 0);
    CHECK(base["tools"][0]["eager_input_streaming"] == true);
    CHECK_FALSE(base["tools"][0].contains("cache_control"));
    CHECK(base["messages"][0]["content"][1]["type"] == "text");
    m.compat.allowEmptySignature = true;
    m.compat.supportsEagerToolInputStreaming = false;
    m.compat.supportsTemperature = false;
    m.compat.supportsCacheControlOnTools = false;
    m.compat.supportsLongCacheRetention = false;
    opt.inference.cacheRetention = CacheRetention::Long;
    const auto wire = detail::buildAnthropicRequest(m, ctx, opt);
    CHECK_FALSE(wire.contains("temperature"));
    CHECK_FALSE(wire["tools"][0].contains("eager_input_streaming"));
    CHECK_FALSE(wire["tools"][0].contains("cache_control"));
    CHECK(wire["messages"][0]["content"][1]["signature"] == "");
    CHECK(wire["messages"].back()["content"][0]["cache_control"]["type"] == "ephemeral");
    CHECK_FALSE(wire["system"][0]["cache_control"].contains("ttl"));
    opt.inference.thinkingEnabled = true;
    m.compat.forceAdaptiveThinking = true;
    CHECK(detail::buildAnthropicRequest(m, ctx, opt).at("thinking").at("type") == "adaptive");
}

TEST_CASE("provider switches do not enable caching or reasoning without explicit options") {
    Model m;
    m.id = "sample";
    m.reasoning = true;
    m.compat.thinkingFormat = "openrouter";
    m.compat.cacheControlFormat = "anthropic";
    m.thinkingLevelMap["off"] = std::nullopt;
    const auto ctx = conversation();
    const auto base = detail::buildOpenAiChatCompletionsRequest(m, ctx, {});
    CHECK_FALSE(base.contains("reasoning"));
    CHECK_FALSE(base.contains("prompt_cache_key"));
    CHECK_FALSE(base["tools"][0].contains("cache_control"));
    StreamOptions opt;
    opt.inference.cacheRetention = CacheRetention::Long;
    opt.inference.sessionId = std::string(90, 'x');
    opt.inference.reasoningEffort = "high";
    m.thinkingLevelMap["high"] = "max";
    const auto wire = detail::buildOpenAiChatCompletionsRequest(m, ctx, opt);
    CHECK(wire["reasoning"]["effort"] == "max");
    CHECK(wire["prompt_cache_key"] == std::string(64, 'x'));
    CHECK(wire["tools"][0]["cache_control"]["ttl"] == "1h");
}
