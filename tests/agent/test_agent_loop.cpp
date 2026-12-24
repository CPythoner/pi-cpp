#include <doctest/doctest.h>

#include "../support/agent_test_support.hpp"

#include <pi/agent/agent.hpp>

#include <pi/ai/events.hpp>

#include <algorithm>
#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <variant>
#include <vector>

namespace {

namespace agent = pi::agent;
namespace ai = pi::ai;
using pi::test_support::FakeTool;
using pi::test_support::ScriptedProvider;
using pi::test_support::eventNames;
using pi::test_support::testModel;
using pi::test_support::textResponse;
using pi::test_support::toolCallResponse;

struct Recorder {
    std::vector<agent::AgentEvent> events;
};

agent::Agent::SubscriptionId subscribe(agent::Agent& agent, Recorder& recorder) {
    return agent.subscribe([&recorder](const agent::AgentEvent& event) { recorder.events.push_back(event); });
}

agent::AgentLoopConfig baseConfig(const ai::Model& model, std::shared_ptr<ai::Provider> provider) {
    agent::AgentLoopConfig config;
    config.model = model;
    config.provider = std::move(provider);
    return config;
}

class NoTerminalProvider final : public ai::Provider {
public:
    ai::AssistantMessageEventStream stream(const ai::Model& model,
                                           const ai::Context&,
                                           const ai::StreamOptions&) override {
        auto stream = ai::createAssistantMessageEventStream();
        ai::EvStart start;
        start.partial = pi::test_support::assistantMessage(model, {});
        stream.push(start);
        stream.end();
        return stream;
    }
};

} // namespace

TEST_CASE("single text response emits the full agent lifecycle") {
    const ai::Model model = testModel();
    auto provider = std::make_shared<ScriptedProvider>(
        std::vector<std::vector<ai::AssistantMessageEvent>>{textResponse(model, "hello")});

    agent::Agent agent(baseConfig(model, provider), agent::AgentOptions{});
    Recorder recorder;
    subscribe(agent, recorder);

    auto future = agent.prompt("hi");
    future.get();
    agent.waitForIdle();

    const auto names = eventNames(recorder.events);
    REQUIRE(!names.empty());
    CHECK(names.front() == "agent_start");
    CHECK(names.at(1) == "turn_start");
    CHECK(names.at(2) == "message_start");
    CHECK(names.at(3) == "message_end");
    CHECK(names.back() == "agent_end");
    CHECK(pi::test_support::countEvents(recorder.events, "tool_execution_start") == 0);

    const auto state = agent.state();
    REQUIRE(state.messages.size() == 2);
    CHECK(std::holds_alternative<ai::UserMessage>(state.messages[0]));
    CHECK(std::holds_alternative<ai::AssistantMessage>(state.messages[1]));
    CHECK_FALSE(state.isStreaming);
    CHECK_FALSE(state.streamingMessage.has_value());

    const auto contexts = provider->contexts();
    REQUIRE(contexts.size() == 1);
    REQUIRE(contexts[0].messages.size() == 1);
    CHECK(std::holds_alternative<ai::UserMessage>(contexts[0].messages[0]));
    CHECK(provider->callCount() == 1);
}

TEST_CASE("tool call loops back with a tool result message") {
    const ai::Model model = testModel();
    auto provider = std::make_shared<ScriptedProvider>(std::vector<std::vector<ai::AssistantMessageEvent>>{
        toolCallResponse(model, {pi::test_support::toolCall("call-1", "echo", {{"value", "x"}})}),
        textResponse(model, "done"),
    });

    auto tool = std::make_shared<FakeTool>(
        "echo",
        [](const agent::AgentToolCallContext& context,
           const ai::CancellationToken&,
           const agent::AgentToolUpdateCallback&) {
            return pi::test_support::toolResult(context.args.at("value").get<std::string>());
        },
        nlohmann::json{{"type", "object"},
                       {"properties", {{"value", {{"type", "string"}}}}},
                       {"required", {"value"}}});

    agent::AgentLoopConfig config = baseConfig(model, provider);
    config.tools = {tool};

    agent::Agent agent(config, agent::AgentOptions{});
    Recorder recorder;
    subscribe(agent, recorder);

    agent.prompt("run echo").get();
    agent.waitForIdle();

    const auto names = eventNames(recorder.events);
    const auto firstTurnEnd = std::find(names.begin(), names.end(), "turn_end");
    REQUIRE(firstTurnEnd != names.end());
    const auto toolStart = std::find(names.begin(), names.end(), "tool_execution_start");
    const auto toolEnd = std::find(names.begin(), names.end(), "tool_execution_end");
    REQUIRE(toolStart != names.end());
    REQUIRE(toolEnd != names.end());
    CHECK(toolStart < firstTurnEnd);
    CHECK(toolEnd < firstTurnEnd);
    CHECK(pi::test_support::countEvents(recorder.events, "turn_start") == 2);
    CHECK(tool->executeCount() == 1);
    CHECK(provider->callCount() == 2);

    const auto contexts = provider->contexts();
    REQUIRE(contexts.size() == 2);
    REQUIRE(contexts[1].messages.size() == 3);
    CHECK(std::holds_alternative<ai::ToolResultMessage>(contexts[1].messages[2]));
    const auto& result = std::get<ai::ToolResultMessage>(contexts[1].messages[2]);
    CHECK(result.toolCallId == "call-1");
    CHECK(result.toolName == "echo");
    CHECK_FALSE(result.isError);
    REQUIRE(!result.content.empty());
    CHECK(std::get<ai::TextContent>(result.content[0]).text == "x");

    const auto state = agent.state();
    REQUIRE(state.messages.size() == 4);
    CHECK(std::holds_alternative<ai::AssistantMessage>(state.messages[1]));
    CHECK(std::holds_alternative<ai::ToolResultMessage>(state.messages[2]));
    CHECK(std::holds_alternative<ai::AssistantMessage>(state.messages[3]));
}

TEST_CASE("provider error terminates the run and can be followed by another prompt") {
    const ai::Model model = testModel();
    auto provider = std::make_shared<ScriptedProvider>(std::vector<std::vector<ai::AssistantMessageEvent>>{
        pi::test_support::errorResponse(model, ai::StopReason::Error, "boom"),
        textResponse(model, "recovered"),
    });

    agent::Agent agent(baseConfig(model, provider), agent::AgentOptions{});
    Recorder recorder;
    subscribe(agent, recorder);

    agent.prompt("first").get();
    agent.waitForIdle();

    const auto names = eventNames(recorder.events);
    CHECK(names.back() == "agent_end");
    CHECK(names.at(names.size() - 2) == "turn_end");

    auto state = agent.state();
    REQUIRE(state.messages.size() == 2);
    const auto& failed = std::get<ai::AssistantMessage>(state.messages[1]);
    CHECK(failed.stopReason == ai::StopReason::Error);
    REQUIRE(state.errorMessage.has_value());
    CHECK(*state.errorMessage == "boom");

    recorder.events.clear();
    agent.prompt("second").get();
    agent.waitForIdle();

    const auto contexts = provider->contexts();
    REQUIRE(contexts.size() == 2);
    // The failed assistant message is not replayed to the provider.
    for (const auto& message : contexts[1].messages) {
        if (const auto* assistant = std::get_if<ai::AssistantMessage>(&message)) {
            CHECK(assistant->stopReason != ai::StopReason::Error);
        }
    }
    state = agent.state();
    REQUIRE(state.messages.size() == 4);
    CHECK(std::holds_alternative<ai::AssistantMessage>(state.messages[3]));
    CHECK(std::holds_alternative<ai::TextContent>(
        std::get<ai::AssistantMessage>(state.messages[3]).content[0]));
}

TEST_CASE("a stream without a terminal event synthesizes an error message") {
    const ai::Model model = testModel();
    auto provider = std::make_shared<NoTerminalProvider>();

    agent::Agent agent(baseConfig(model, provider), agent::AgentOptions{});
    Recorder recorder;
    subscribe(agent, recorder);

    agent.prompt("hi").get();
    agent.waitForIdle();

    const auto state = agent.state();
    REQUIRE(state.messages.size() == 2);
    const auto& assistant = std::get<ai::AssistantMessage>(state.messages[1]);
    CHECK(assistant.stopReason == ai::StopReason::Error);
    REQUIRE(assistant.errorMessage.has_value());
    CHECK(assistant.errorMessage->find("terminal event") != std::string::npos);
    CHECK(pi::test_support::eventName(recorder.events.back()) == "agent_end");
}

TEST_CASE("prepareNextTurn can replace the model for the next turn") {
    const ai::Model model = testModel();
    auto provider = std::make_shared<ScriptedProvider>(std::vector<std::vector<ai::AssistantMessageEvent>>{
        toolCallResponse(model, {pi::test_support::toolCall("call-1", "echo", nlohmann::json::object())}),
        textResponse(model, "done"),
    });

    auto tool = std::make_shared<FakeTool>(
        "echo",
        [](const agent::AgentToolCallContext&,
           const ai::CancellationToken&,
           const agent::AgentToolUpdateCallback&) {
            return pi::test_support::toolResult("ok");
        });

    ai::Model nextModel = model;
    nextModel.id = "next-model";

    agent::AgentLoopConfig config = baseConfig(model, provider);
    config.tools = {tool};
    config.prepareNextTurn = [nextModel](const agent::TurnContext&) {
        agent::TurnSnapshot snapshot;
        snapshot.model = nextModel;
        return std::optional<agent::TurnSnapshot>(snapshot);
    };

    agent::Agent agent(config, agent::AgentOptions{});
    agent.prompt("go").get();
    agent.waitForIdle();

    CHECK(agent.state().model.id == "next-model");
    CHECK(provider->callCount() == 2);
}

TEST_CASE("shouldStopAfterTurn exits before another provider request") {
    const ai::Model model = testModel();
    auto provider = std::make_shared<ScriptedProvider>(std::vector<std::vector<ai::AssistantMessageEvent>>{
        textResponse(model, "first"),
        textResponse(model, "second"),
    });

    agent::AgentLoopConfig config = baseConfig(model, provider);
    config.shouldStopAfterTurn = [](const agent::ShouldStopAfterTurnContext&) { return true; };

    agent::Agent agent(config, agent::AgentOptions{});
    Recorder recorder;
    subscribe(agent, recorder);
    agent.prompt("go").get();
    agent.waitForIdle();

    CHECK(provider->callCount() == 1);
    CHECK(pi::test_support::eventName(recorder.events.back()) == "agent_end");
}

TEST_CASE("transformContext and convertToLlm control the provider request") {
    const ai::Model model = testModel();
    auto provider = std::make_shared<ScriptedProvider>(
        std::vector<std::vector<ai::AssistantMessageEvent>>{textResponse(model, "ok")});

    agent::AgentLoopConfig config = baseConfig(model, provider);
    config.transformContext = [](const std::vector<agent::AgentMessage>& messages,
                                 const ai::CancellationToken&) {
        auto transformed = messages;
        transformed.push_back(pi::test_support::userMessage("injected"));
        return transformed;
    };
    config.convertToLlm = [](const std::vector<agent::AgentMessage>& messages) {
        std::vector<ai::Message> converted;
        for (const auto& message : messages) {
            if (const auto* user = std::get_if<ai::UserMessage>(&message)) {
                converted.emplace_back(*user);
            }
        }
        return converted;
    };

    agent::Agent agent(config, agent::AgentOptions{});
    agent.prompt("visible").get();
    agent.waitForIdle();

    const auto contexts = provider->contexts();
    REQUIRE(contexts.size() == 1);
    REQUIRE(contexts[0].messages.size() == 2);
    const auto& injected = std::get<ai::UserMessage>(contexts[0].messages[1]).content;
    CHECK(std::get<std::vector<ai::ContentBlock>>(injected)[0].index() == 0);
}
