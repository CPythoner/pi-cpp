#include <doctest/doctest.h>

#include <pi/agent/agent.hpp>
#include <pi/agent/events.hpp>
#include <pi/agent/message.hpp>
#include <pi/agent/queue_mode.hpp>
#include <pi/agent/tool.hpp>

#include <nlohmann/json.hpp>

#include <string>
#include <variant>
#include <vector>

TEST_CASE("agent public contracts expose the documented defaults") {
    CHECK_FALSE(pi::agent::QueueMode::OneAtATime == pi::agent::QueueMode::All);

    pi::agent::AgentLoopConfig config;
    CHECK(config.toolExecution == pi::agent::ToolExecutionMode::Parallel);
    CHECK(config.tools.empty());

    pi::agent::AgentOptions options;
    CHECK(options.steeringMode == pi::agent::QueueMode::OneAtATime);
    CHECK(options.followUpMode == pi::agent::QueueMode::OneAtATime);

    pi::agent::AgentState state;
    CHECK_FALSE(state.isStreaming);
    CHECK(state.messages.empty());
    CHECK(state.pendingToolCalls.empty());
}

TEST_CASE("AgentToolResult round-trips through JSON") {
    pi::agent::AgentToolResult result;
    pi::ai::TextContent text;
    text.text = "hello";
    result.content = {pi::ai::ContentBlock{text}};
    result.details = nlohmann::json{{"value", 1}};
    result.terminate = true;

    const nlohmann::json encoded = result;
    CHECK(encoded.at("terminate") == true);

    const auto decoded = encoded.get<pi::agent::AgentToolResult>();
    CHECK(decoded.terminate);
    CHECK(decoded.details.at("value") == 1);
    REQUIRE(decoded.content.size() == 1);
    CHECK(std::get<pi::ai::TextContent>(decoded.content[0]).text == "hello");
}
