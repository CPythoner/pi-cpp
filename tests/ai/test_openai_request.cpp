#include <doctest/doctest.h>

#include "ai/openai_request.hpp"

#include <pi/ai/message.hpp>
#include <pi/ai/provider.hpp>

#include <nlohmann/json.hpp>

#include <optional>
#include <string>
#include <vector>

namespace ai = pi::ai;
namespace detail = pi::ai::detail;

namespace {

ai::Model makeModel() {
    ai::Model model;
    model.id = "gpt-test";
    model.api = "openai-completions";
    model.provider = "openai";
    model.baseUrl = "https://example.invalid/v1";
    return model;
}

} // namespace

TEST_CASE("OpenAI request builder maps core conversation and tool fields") {
    ai::Context context;
    context.systemPrompt = "You are concise.";

    ai::UserMessage user;
    user.content = std::string("read the file");
    context.messages.emplace_back(user);

    ai::AssistantMessage assistant;
    assistant.content.emplace_back(ai::TextContent{"I will read it.", std::nullopt});
    assistant.content.emplace_back(ai::ToolCall{
        "call-1",
        "read",
        nlohmann::json{{"path", "README.md"}},
        std::nullopt,
    });
    context.messages.emplace_back(assistant);

    ai::ToolResultMessage result;
    result.toolCallId = "call-1";
    result.toolName = "read";
    result.content.emplace_back(ai::TextContent{"contents", std::nullopt});
    context.messages.emplace_back(result);

    context.tools.push_back(ai::ToolDefinition{
        "read",
        "Read a file",
        nlohmann::json{
            {"type", "object"},
            {"properties", {{"path", {{"type", "string"}}}}},
            {"required", nlohmann::json::array({"path"})},
        },
    });

    ai::StreamOptions options;
    options.temperature = 0.25;
    options.maxTokens = 256;

    auto model = makeModel();
    model.compat.maxTokensField = "max_tokens";
    model.compat.requiresToolResultName = true;
    const auto request = detail::buildOpenAiChatCompletionsRequest(model, context, options);

    CHECK_EQ(request.at("model"), "gpt-test");
    CHECK_EQ(request.at("stream"), true);
    CHECK_EQ(request.at("stream_options").at("include_usage"), true);
    CHECK_EQ(request.at("temperature"), 0.25);
    CHECK_EQ(request.at("max_tokens"), 256);

    const auto& messages = request.at("messages");
    REQUIRE_EQ(messages.size(), 4);
    CHECK_EQ(messages[0].at("role"), "system");
    CHECK_EQ(messages[0].at("content"), "You are concise.");
    CHECK_EQ(messages[1].at("role"), "user");
    CHECK_EQ(messages[1].at("content"), "read the file");

    CHECK_EQ(messages[2].at("role"), "assistant");
    CHECK_EQ(messages[2].at("content"), "I will read it.");
    REQUIRE_EQ(messages[2].at("tool_calls").size(), 1);
    CHECK_EQ(messages[2]["tool_calls"][0].at("id"), "call-1");
    CHECK_EQ(messages[2]["tool_calls"][0].at("type"), "function");
    CHECK_EQ(messages[2]["tool_calls"][0]["function"].at("name"), "read");
    CHECK_EQ(messages[2]["tool_calls"][0]["function"].at("arguments"), "{\"path\":\"README.md\"}");

    CHECK_EQ(messages[3].at("role"), "tool");
    CHECK_EQ(messages[3].at("tool_call_id"), "call-1");
    CHECK_EQ(messages[3].at("name"), "read");
    CHECK_EQ(messages[3].at("content"), "contents");

    const auto& tools = request.at("tools");
    REQUIRE_EQ(tools.size(), 1);
    CHECK_EQ(tools[0].at("type"), "function");
    CHECK_EQ(tools[0]["function"].at("name"), "read");
    CHECK_EQ(tools[0]["function"].at("description"), "Read a file");
    CHECK_EQ(tools[0]["function"]["parameters"].at("type"), "object");
}

TEST_CASE("OpenAI request builder maps multimodal user content to data URI parts") {
    ai::Context context;

    ai::UserMessage user;
    std::vector<ai::ContentBlock> content;
    content.emplace_back(ai::TextContent{"describe this", std::nullopt});
    content.emplace_back(ai::ImageContent{"aGVsbG8=", "image/png"});
    user.content = std::move(content);
    context.messages.emplace_back(std::move(user));

    const auto request = detail::buildOpenAiChatCompletionsRequest(
        makeModel(),
        context,
        ai::StreamOptions{});

    const auto& parts = request.at("messages")[0].at("content");
    REQUIRE(parts.is_array());
    REQUIRE_EQ(parts.size(), 2);
    CHECK_EQ(parts[0].at("type"), "text");
    CHECK_EQ(parts[0].at("text"), "describe this");
    CHECK_EQ(parts[1].at("type"), "image_url");
    CHECK_EQ(parts[1]["image_url"].at("url"), "data:image/png;base64,aGVsbG8=");
}

TEST_CASE("OpenAI request builder replays thinking by its signature field") {
    ai::Context context;
    auto target = makeModel();
    ai::AssistantMessage assistant;
    assistant.provider = target.provider;
    assistant.api = target.api;
    assistant.model = target.id;
    assistant.content.emplace_back(ai::ThinkingContent{
        "first thought",
        std::optional<std::string>{"reasoning_content"},
        false,
    });
    assistant.content.emplace_back(ai::ThinkingContent{
        "second thought",
        std::optional<std::string>{"other_signature"},
        false,
    });
    assistant.content.emplace_back(ai::TextContent{"answer", std::nullopt});
    context.messages.emplace_back(std::move(assistant));

    const auto request = detail::buildOpenAiChatCompletionsRequest(
        target,
        context,
        ai::StreamOptions{});

    const auto& message = request.at("messages")[0];
    CHECK_EQ(message.at("role"), "assistant");
    CHECK_EQ(message.at("content"), "answer");
    CHECK_EQ(message.at("reasoning_content"), "first thought\nsecond thought");
    CHECK_FALSE(message.contains("other_signature"));
}

TEST_CASE("OpenAI request builder normalizes opencode reasoning signature") {
    ai::Context context;
    auto target = makeModel();
    target.provider = "opencode-go";
    ai::AssistantMessage assistant;
    assistant.provider = target.provider;
    assistant.api = target.api;
    assistant.model = target.id;
    assistant.content.emplace_back(ai::ThinkingContent{
        "thought",
        std::optional<std::string>{"reasoning"},
        false,
    });
    assistant.content.emplace_back(ai::TextContent{"answer", std::nullopt});
    context.messages.emplace_back(std::move(assistant));

    const auto request = detail::buildOpenAiChatCompletionsRequest(
        target,
        context,
        ai::StreamOptions{});

    const auto& message = request.at("messages")[0];
    CHECK_EQ(message.at("reasoning_content"), "thought");
    CHECK_FALSE(message.contains("reasoning"));
}

TEST_CASE("OpenAI request builder restores JSON tool reasoning details") {
    ai::Context context;
    auto target = makeModel();
    ai::AssistantMessage assistant;
    assistant.provider = target.provider;
    assistant.api = target.api;
    assistant.model = target.id;
    assistant.content.emplace_back(ai::ToolCall{
        "call-1",
        "read",
        nlohmann::json::object(),
        std::optional<std::string>{
            R"({"type":"reasoning.encrypted","id":"call-1","data":"opaque"})"},
    });
    context.messages.emplace_back(std::move(assistant));

    const auto request = detail::buildOpenAiChatCompletionsRequest(
        target,
        context,
        ai::StreamOptions{});

    const auto& message = request.at("messages")[0];
    REQUIRE(message.contains("reasoning_details"));
    REQUIRE_EQ(message.at("reasoning_details").size(), 1);
    CHECK_EQ(message["reasoning_details"][0].at("type"), "reasoning.encrypted");
    CHECK_EQ(message["reasoning_details"][0].at("id"), "call-1");
    CHECK_EQ(message["reasoning_details"][0].at("data"), "opaque");
}

TEST_CASE("OpenAI request builder ignores opaque non-JSON tool signatures") {
    ai::Context context;
    auto target = makeModel();
    ai::AssistantMessage assistant;
    assistant.provider = target.provider;
    assistant.api = target.api;
    assistant.model = target.id;
    assistant.content.emplace_back(ai::ToolCall{
        "call-1",
        "read",
        nlohmann::json::object(),
        std::optional<std::string>{"opaque-google-signature"},
    });
    context.messages.emplace_back(std::move(assistant));

    const auto request = detail::buildOpenAiChatCompletionsRequest(
        target,
        context,
        ai::StreamOptions{});

    CHECK_FALSE(request.at("messages")[0].contains("reasoning_details"));
}

TEST_CASE("OpenAI request builder omits optional fields when not requested") {
    ai::Context context;
    ai::UserMessage user;
    user.content = std::string("hello");
    context.messages.emplace_back(user);

    const auto request = detail::buildOpenAiChatCompletionsRequest(
        makeModel(),
        context,
        ai::StreamOptions{});

    CHECK_FALSE(request.contains("temperature"));
    CHECK_FALSE(request.contains("max_tokens"));
    CHECK_FALSE(request.contains("max_completion_tokens"));
    CHECK_FALSE(request.contains("tools"));
    CHECK_EQ(request.at("messages").size(), 1);
}

TEST_CASE("cross-model replay strips private fields and pairs normalized tool ids") {
    auto target = makeModel();
    ai::AssistantMessage source;
    source.model = target.id;
    source.provider = target.provider;
    source.api = target.api;
    SUBCASE("different model") { source.model = "other"; }
    SUBCASE("different protocol") { source.api = "anthropic-messages"; }
    SUBCASE("different provider") { source.provider = "remote"; }
    const std::string id = "tool.a|opaque";
    source.content = {ai::ThinkingContent{"visible", "foreign-signature", false},
                      ai::ThinkingContent{"hidden", "opaque", true}, ai::TextContent{" answer", {}},
                      ai::ToolCall{id, "read", nlohmann::json::object(), R"({"data":"private"})"}};
    ai::Context context;
    context.messages = {source, ai::ToolResultMessage{id, "read", {ai::TextContent{"ok", {}}}, {}, false, 1}};
    const auto before = nlohmann::json(context.messages);
    const auto messages = detail::buildOpenAiChatCompletionsRequest(target, context, {}).at("messages");
    CHECK(messages[0]["content"] == "visible answer");
    CHECK_FALSE(messages[0].contains("foreign-signature"));
    CHECK_FALSE(messages[0].contains("reasoning_details"));
    CHECK(messages[0]["tool_calls"][0]["id"] == "tool_a");
    CHECK(messages[1]["tool_call_id"] == "tool_a");
    CHECK(nlohmann::json(context.messages) == before);
}
