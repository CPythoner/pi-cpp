#include <doctest/doctest.h>

#include "../support/agent_test_support.hpp"

#include <pi/agent/agent.hpp>

#include <chrono>
#include <future>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <variant>
#include <vector>

namespace {

namespace agent = pi::agent;
namespace ai = pi::ai;
using pi::test_support::AbortAwareProvider;
using pi::test_support::FakeTool;
using pi::test_support::ScriptedProvider;
using pi::test_support::assistantMessage;
using pi::test_support::errorResponse;
using pi::test_support::testModel;
using pi::test_support::textResponse;
using pi::test_support::toolCall;
using pi::test_support::toolCallResponse;
using pi::test_support::toolResult;

template <typename Predicate>
bool waitUntil(Predicate predicate, std::chrono::milliseconds timeout = std::chrono::milliseconds(2000)) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return predicate();
}

agent::Agent createAgent(agent::AgentLoopConfig config) {
    return agent::Agent(std::move(config));
}

agent::AgentLoopConfig baseConfig(const ai::Model& model, std::shared_ptr<ai::Provider> provider) {
    agent::AgentLoopConfig config;
    config.model = model;
    config.provider = std::move(provider);
    return config;
}

} // namespace

TEST_CASE("listeners are invoked in subscription order and can be removed") {
    const ai::Model model = testModel();
    auto provider = std::make_shared<ScriptedProvider>(
        std::vector<std::vector<ai::AssistantMessageEvent>>{textResponse(model, "ok")});

    agent::Agent agent(baseConfig(model, provider), agent::AgentOptions{});
    std::string order;
    const auto first = agent.subscribe([&order](const agent::AgentEvent& event) {
        if (std::holds_alternative<agent::EvAgentStart>(event)) order += "a";
    });
    agent.subscribe([&order](const agent::AgentEvent& event) {
        if (std::holds_alternative<agent::EvAgentStart>(event)) order += "b";
    });

    agent.prompt("hello").get();
    agent.waitForIdle();
    CHECK(order == "ab");

    agent.unsubscribe(first);
    order.clear();
    agent.prompt("again").get();
    agent.waitForIdle();
    CHECK(order == "b");
}

TEST_CASE("a throwing listener fails the run instead of escaping the thread") {
    const ai::Model model = testModel();
    auto provider = std::make_shared<ScriptedProvider>(
        std::vector<std::vector<ai::AssistantMessageEvent>>{textResponse(model, "ok")});

    agent::Agent agent(baseConfig(model, provider), agent::AgentOptions{});
    agent.subscribe([](const agent::AgentEvent& event) {
        if (const auto* start = std::get_if<agent::EvMessageStart>(&event)) {
            if (std::holds_alternative<ai::AssistantMessage>(start->message)) {
                throw std::runtime_error("listener boom");
            }
        }
    });

    agent.prompt("hello").get();
    agent.waitForIdle();

    const auto state = agent.state();
    REQUIRE(state.messages.size() == 2);
    const auto& failure = std::get<ai::AssistantMessage>(state.messages[1]);
    CHECK(failure.stopReason == ai::StopReason::Error);
    REQUIRE(failure.errorMessage.has_value());
    CHECK(*failure.errorMessage == "listener boom");
    CHECK_FALSE(state.isStreaming);
}

TEST_CASE("prompt while a run is active throws") {
    const ai::Model model = testModel();
    auto provider = std::make_shared<AbortAwareProvider>();

    agent::Agent agent(baseConfig(model, provider), agent::AgentOptions{});
    auto first = agent.prompt("first");
    CHECK(agent.isStreaming());
    CHECK_THROWS_AS(agent.prompt("second"), std::logic_error);
    CHECK_THROWS_AS(agent.continueRun(), std::logic_error);

    agent.abort();
    first.get();
    agent.waitForIdle();
    CHECK_FALSE(agent.isStreaming());
}

TEST_CASE("abort during streaming terminates with an aborted message") {
    const ai::Model model = testModel();
    auto provider = std::make_shared<AbortAwareProvider>();

    agent::Agent agent(baseConfig(model, provider), agent::AgentOptions{});
    std::vector<agent::AgentEvent> events;
    agent.subscribe([&agent, &events](const agent::AgentEvent& event) {
        events.push_back(event);
        if (const auto* start = std::get_if<agent::EvMessageStart>(&event)) {
            if (std::holds_alternative<ai::AssistantMessage>(start->message)) {
                agent.abort();
            }
        }
    });

    agent.prompt("hello").get();
    agent.waitForIdle();

    const auto state = agent.state();
    REQUIRE(state.messages.size() == 2);
    const auto& assistant = std::get<ai::AssistantMessage>(state.messages[1]);
    CHECK(assistant.stopReason == ai::StopReason::Aborted);
    REQUIRE(state.errorMessage.has_value());
    CHECK(*state.errorMessage == "aborted");
    REQUIRE(!events.empty());
    CHECK(pi::test_support::eventName(events.back()) == "agent_end");
}

TEST_CASE("abort during tool execution is observed by the tool") {
    const ai::Model model = testModel();
    auto provider = std::make_shared<ScriptedProvider>(std::vector<std::vector<ai::AssistantMessageEvent>>{
        toolCallResponse(model, {toolCall("c1", "wait", nlohmann::json::object())}),
        errorResponse(model, ai::StopReason::Aborted, "aborted"),
    });

    auto tool = std::make_shared<FakeTool>(
        "wait",
        [](const agent::AgentToolCallContext&,
           const ai::CancellationToken& signal,
           const agent::AgentToolUpdateCallback&) -> agent::AgentToolResult {
            signal.wait_for(std::chrono::seconds(2));
            throw std::runtime_error("Operation aborted");
        },
        nlohmann::json{{"type", "object"}});

    agent::AgentLoopConfig config = baseConfig(model, provider);
    config.tools = {tool};

    agent::Agent agent(config, agent::AgentOptions{});
    agent.subscribe([&agent](const agent::AgentEvent& event) {
        if (std::holds_alternative<agent::EvToolExecutionStart>(event)) agent.abort();
    });

    agent.prompt("run").get();
    agent.waitForIdle();

    const auto contexts = provider->contexts();
    REQUIRE(contexts.size() == 2);
    const auto& result = std::get<ai::ToolResultMessage>(contexts[1].messages.back());
    CHECK(result.isError);
    CHECK(std::get<ai::TextContent>(result.content[0]).text == "Operation aborted");
    CHECK(std::get<ai::AssistantMessage>(agent.state().messages.back()).stopReason ==
          ai::StopReason::Aborted);
}

TEST_CASE("waitForIdle from a listener throws instead of deadlocking") {
    const ai::Model model = testModel();
    auto provider = std::make_shared<ScriptedProvider>(
        std::vector<std::vector<ai::AssistantMessageEvent>>{textResponse(model, "ok")});

    agent::Agent agent(baseConfig(model, provider), agent::AgentOptions{});
    bool sawLogicError = false;
    agent.subscribe([&agent, &sawLogicError](const agent::AgentEvent& event) {
        if (!std::holds_alternative<agent::EvAgentStart>(event)) return;
        try {
            agent.waitForIdle();
        } catch (const std::logic_error&) {
            sawLogicError = true;
        }
    });

    agent.prompt("hello").get();
    agent.waitForIdle();
    CHECK(sawLogicError);
}

TEST_CASE("state exposes the streaming message while a run is active") {
    const ai::Model model = testModel();
    auto provider = std::make_shared<AbortAwareProvider>();

    agent::Agent agent(baseConfig(model, provider), agent::AgentOptions{});
    auto future = agent.prompt("hello");

    CHECK(waitUntil([&agent] { return agent.state().streamingMessage.has_value(); }));
    CHECK(agent.state().isStreaming);

    agent.abort();
    future.get();
    agent.waitForIdle();
}

TEST_CASE("destroying an agent during a run aborts and joins the run thread") {
    const ai::Model model = testModel();
    auto provider = std::make_shared<AbortAwareProvider>();

    auto agent = std::make_unique<agent::Agent>(baseConfig(model, provider), agent::AgentOptions{});
    auto future = agent->prompt("hello");
    agent.reset();

    future.get();
}

TEST_CASE("agent validates its configuration") {
    const ai::Model model = testModel();
    auto provider = std::make_shared<ScriptedProvider>(
        std::vector<std::vector<ai::AssistantMessageEvent>>{});

    {
        agent::AgentLoopConfig config = baseConfig(model, nullptr);
        CHECK_THROWS_AS(createAgent(config), std::invalid_argument);
    }

    {
        agent::AgentLoopConfig config = baseConfig(model, provider);
        config.model.id.clear();
        CHECK_THROWS_AS(createAgent(config), std::invalid_argument);
    }

    {
        agent::AgentLoopConfig config = baseConfig(model, provider);
        config.tools = {
            std::make_shared<FakeTool>("dup", [](const agent::AgentToolCallContext&,
                                                 const ai::CancellationToken&,
                                                 const agent::AgentToolUpdateCallback&) {
                return toolResult("a");
            }),
            std::make_shared<FakeTool>("dup", [](const agent::AgentToolCallContext&,
                                                 const ai::CancellationToken&,
                                                 const agent::AgentToolUpdateCallback&) {
                return toolResult("b");
            }),
        };
        CHECK_THROWS_AS(createAgent(config), std::invalid_argument);
    }
}

TEST_CASE("an aborted stream can be followed by a fresh run on the same Agent") {
    const auto model = testModel();
    auto config = baseConfig(model, nullptr);
    auto retry = std::make_shared<ScriptedProvider>(
        std::vector<std::vector<ai::AssistantMessageEvent>>{textResponse(model, "recovered")});
    bool first = true;
    config.streamFn = [retry, &first](const ai::Model& m, const ai::Context& context,
                                            const ai::StreamOptions& options) {
        if (std::exchange(first, false)) return AbortAwareProvider{}.stream(m, context, options);
        return retry->stream(m, context, options);
    };
    agent::Agent run(config);
    int ends = 0;
    run.subscribe([&](const agent::AgentEvent& event) {
        if (std::holds_alternative<agent::EvAgentEnd>(event)) ++ends;
        if (const auto* start = std::get_if<agent::EvMessageStart>(&event)) {
            if (!ends && std::holds_alternative<ai::AssistantMessage>(start->message)) run.abort();
        }
    });
    run.prompt("first").get();
    CHECK(run.state().errorMessage == "aborted");
    run.prompt("retry").get();
    CHECK(ends == 2);
    CHECK_FALSE(run.state().errorMessage.has_value());
    REQUIRE(retry->callCount() == 1);
    CHECK_FALSE(retry->options().front().cancellation->requested());
}

TEST_CASE("a progress listener can abort a running tool and then prompt again") {
    const auto model = testModel();
    auto provider = std::make_shared<ScriptedProvider>(std::vector<std::vector<ai::AssistantMessageEvent>>{
        toolCallResponse(model, {toolCall("c1", "wait", nlohmann::json::object())}),
        errorResponse(model, ai::StopReason::Aborted, "aborted"),
        textResponse(model, "ok"),
    });
    auto config = baseConfig(model, provider);
    bool stopped = false;
    config.tools = {std::make_shared<FakeTool>(
        "wait", [&](const agent::AgentToolCallContext&, const ai::CancellationToken& signal,
                    const agent::AgentToolUpdateCallback& update) {
            update(toolResult("working"));
            stopped = signal.wait_for(std::chrono::seconds(3));
            return toolResult("cancelled");
        })};
    agent::Agent run(config);
    int ends = 0;
    run.subscribe([&](const agent::AgentEvent& event) {
        if (std::holds_alternative<agent::EvToolExecutionUpdate>(event)) run.abort();
        if (std::holds_alternative<agent::EvAgentEnd>(event)) ++ends;
    });
    run.prompt("first").get();
    CHECK(stopped);
    CHECK(run.state().errorMessage == "aborted");
    run.prompt("retry").get();
    CHECK(ends == 2);
    CHECK_FALSE(run.state().errorMessage.has_value());
    CHECK(run.state().pendingToolCalls.empty());
    REQUIRE(provider->callCount() == 3);
    CHECK_FALSE(provider->options().back().cancellation->requested());
}

TEST_CASE("a listener may release the last Agent owner without dispatching more callbacks") {
    const auto model = testModel();
    auto provider = std::make_shared<AbortAwareProvider>();
    auto owner = std::make_unique<agent::Agent>(baseConfig(model, provider));
    std::promise<void> armed;
    auto ready = armed.get_future();
    int callbacksAfterRelease = 0;
    owner->subscribe([&](const agent::AgentEvent& event) {
        if (std::holds_alternative<agent::EvAgentStart>(event)) {
            ready.wait();
            owner.reset();
        }
    });
    owner->subscribe([&](const agent::AgentEvent&) { ++callbacksAfterRelease; });
    auto finished = owner->prompt("release");
    armed.set_value();
    finished.get();
    CHECK_FALSE(owner);
    CHECK(callbacksAfterRelease == 0);
}
