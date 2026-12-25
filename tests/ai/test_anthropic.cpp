#include <doctest/doctest.h>
#include "ai/anthropic_messages.hpp"
#include <pi/ai/anthropic_messages.hpp>

using namespace pi::ai;
namespace {
using Json = nlohmann::json;

std::string frame(const Json& value) {
    return "event: " + value.at("type").get<std::string>() + "\r\ndata: " + value.dump() + "\r\n\r\n";
}

const auto begin =
    frame({{"type", "message_start"}, {"message", {{"id", "m"}, {"usage", {{"input_tokens", 5}}}}}});
const auto text =
    frame({{"type", "content_block_start"}, {"index", 0}, {"content_block", {{"type", "text"}}}});
const auto end = frame({{"type", "content_block_stop"}, {"index", 0}});
const auto stop = frame(
    {{"type", "message_delta"}, {"delta", {{"stop_reason", "end_turn"}}}, {"usage", {{"output_tokens", 2}}}});
const auto done = frame({{"type", "message_stop"}});
} // namespace

TEST_CASE("Anthropic byte fragments, snapshots and a single terminal event") {
    detail::AnthropicDecoder decoder(Model{}, 12, false);
    const auto delta = frame({{"type", "content_block_delta"},
                              {"index", 0},
                              {"delta", {{"type", "text_delta"}, {"text", "中文😀"}}}});
    const auto bytes = begin + text + delta + end + stop + done + done;
    for (char c : bytes)
        decoder.feed(std::string_view(&c, 1));
    decoder.finish();
    decoder.fail("late");
    auto stream = decoder.stream();
    REQUIRE(decoder.terminal());
    auto first = stream.next();
    REQUIRE(first.has_value());
    CHECK(std::get<EvStart>(*first).partial.content.empty());
    auto open = stream.next();
    REQUIRE(open.has_value());
    CHECK(std::get<TextContent>(std::get<EvTextStart>(*open).partial.content[0]).text.empty());
    const auto result = stream.result();
    CHECK(result.responseId == "m");
    CHECK(result.usage.totalTokens == 7);
    CHECK(std::get<TextContent>(result.content[0]).text == "中文😀");
    int remaining = 0;
    while (stream.next())
        ++remaining;
    CHECK(remaining == 3);
}

TEST_CASE("Anthropic malformed, incomplete and mismatched streams are never successful") {
    const auto tool = frame({{"type", "content_block_start"},
                             {"index", 0},
                             {"content_block", {{"type", "tool_use"}, {"id", "id"}, {"name", "read"}}}});
    const auto incomplete =
        frame({{"type", "content_block_delta"},
               {"index", 0},
               {"delta", {{"type", "input_json_delta"}, {"partial_json", "{\"path\":"}}}});
    const auto huge = frame({{"type", "message_delta"},
                             {"delta", {{"stop_reason", "end_turn"}}},
                             {"usage", {{"output_tokens", 9223372036854775807LL}}}});
    for (const auto& bad :
         {done, begin + text + end + stop, begin + text + stop + done, begin + text + text, begin + end,
          begin + huge + done, begin + done, begin + tool + incomplete + end + stop + done,
          begin + text + incomplete, begin + "event: error\ndata: secret\n\n",
          begin + "event: message_delta\ndata: secret\n\n"}) {
        detail::AnthropicDecoder decoder(Model{}, 1, false);
        decoder.feed(bad);
        decoder.finish();
        auto events = decoder.stream();
        REQUIRE(decoder.terminal());
        CHECK(events.result().stopReason == StopReason::Error);
        CHECK(events.result().errorMessage->find("secret") == std::string::npos);
        while (auto event = events.next())
            CHECK_FALSE(std::holds_alternative<EvToolCallEnd>(*event));
    }
}

TEST_CASE("Anthropic replay isolates signatures and groups adjacent tool results") {
    Model model;
    model.id = "sample";
    model.api = "anthropic-messages";
    model.maxTokens = 512;
    model.input.push_back(ModelInput::Image);
    Context context;
    context.messages.emplace_back(
        UserMessage{std::vector<ContentBlock>{ImageContent{"aQ==", "image/png"}}, 1});
    AssistantMessage reply;
    reply.model = model.id;
    reply.api = model.api;
    reply.content = {ThinkingContent{"thought", "sig", false}, ThinkingContent{"", "opaque", true},
                     ToolCall{"a", "read", Json::object(), {}}, ToolCall{"b", "read", Json::object(), {}}};
    context.messages.emplace_back(reply);
    for (auto id : {"a", "b"})
        context.messages.emplace_back(ToolResultMessage{id, "read", {TextContent{"file", {}}}, {}, false, 1});
    auto body = detail::buildAnthropicRequest(model, context, {});
    const auto& messages = body.at("messages");
    CHECK(messages.size() == 3);
    CHECK(messages[0]["content"][0]["source"]["data"] == "aQ==");
    CHECK(messages[1]["content"][0]["signature"] == "sig");
    CHECK(messages[1]["content"][1]["data"] == "opaque");
    CHECK(messages[2]["content"].size() == 2);
    CHECK(messages[2]["content"][1]["tool_use_id"] == "b");
    model.id = "other";
    const auto json = detail::buildAnthropicRequest(model, context, {}).dump();
    CHECK(json.find("opaque") == std::string::npos);
    CHECK(json.find("sig") == std::string::npos);
}

TEST_CASE("Anthropic requires credentials and observes pre-cancellation") {
    Model model;
    model.maxTokens = 256;
    model.baseUrl = "http://127.0.0.1:1";
    AnthropicMessagesProvider client;
    StreamOptions options;
    CHECK(client.stream(model, {}, options).result().stopReason == StopReason::Error);
    options.apiKey = "test";
    options.cancellation = std::make_shared<CancellationToken>();
    options.cancellation->request();
    CHECK(client.stream(model, {}, options).result().stopReason == StopReason::Aborted);
}
