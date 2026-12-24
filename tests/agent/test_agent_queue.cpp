#include <doctest/doctest.h>

#include "../support/agent_test_support.hpp"

#include <pi/agent/agent.hpp>

#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

namespace {

namespace agent = pi::agent;
namespace ai = pi::ai;
using pi::test_support::ScriptedProvider;
using pi::test_support::assistantMessage;
using pi::test_support::eventName;
using pi::test_support::testModel;
using pi::test_support::textResponse;
using pi::test_support::userMessage;

agent::AgentLoopConfig baseConfig(const ai::Model& model, std::shared_ptr<ai::Provider> provider) {
    agent::AgentLoopConfig config;
    config.model = model;
    config.provider = std::move(provider);
    return config;
}

struct Recorder {
    std::vector<agent::AgentEvent> events;
};

agent::Agent::SubscriptionId subscribe(agent::Agent& agent, Recorder& recorder) {
    return agent.subscribe([&recorder](const agent::AgentEvent& event) {
        recorder.events.push_back(event);
    });
}

std::string textOf(const ai::UserMessage& message) {
    if (const auto* text = std::get_if<std::string>(&message.content)) return *text;
    for (const auto& block : std::get<std::vector<ai::ContentBlock>>(message.content)) {
        if (const auto* text = std::get_if<ai::TextContent>(&block)) return text->text;
    }
    return {};
}

} // namespace

TEST_CASE("one-at-a-time steering drains one message per turn") {
    const ai::Model model = testModel();
    auto provider = std::make_shared<ScriptedProvider>(std::vector<std::vector<ai::AssistantMessageEvent>>{
        textResponse(model, "first"),
        textResponse(model, "second"),
    });

    agent::AgentOptions options;
    options.steeringMode = agent::QueueMode::OneAtATime;
    agent::Agent agent(baseConfig(model, provider), options);
    Recorder recorder;
    subscribe(agent, recorder);

    agent.steer(agent::AgentMessage{userMessage("steer-1", 2)});
    agent.steer(agent::AgentMessage{userMessage("steer-2", 3)});

    agent.prompt("prompt").get();
    agent.waitForIdle();

    CHECK(provider->callCount() == 2);
    const auto contexts = provider->contexts();
    REQUIRE(contexts.size() == 2);
    REQUIRE(contexts[0].messages.size() == 2);
    REQUIRE(contexts[1].messages.size() == 4);

    CHECK(textOf(std::get<ai::UserMessage>(contexts[0].messages[1])) == "steer-1");
    CHECK(textOf(std::get<ai::UserMessage>(contexts[1].messages[3])) == "steer-2");
    CHECK(pi::test_support::countEvents(recorder.events, "turn_start") == 2);
    const auto state = agent.state();
    REQUIRE(state.messages.size() == 5);
}

TEST_CASE("all-mode steering drains every queued message at the startup poll") {
    const ai::Model model = testModel();
    auto provider = std::make_shared<ScriptedProvider>(
        std::vector<std::vector<ai::AssistantMessageEvent>>{textResponse(model, "done")});

    agent::AgentOptions options;
    options.steeringMode = agent::QueueMode::All;
    agent::Agent agent(baseConfig(model, provider), options);

    agent.steer(agent::AgentMessage{userMessage("steer-1", 2)});
    agent.steer(agent::AgentMessage{userMessage("steer-2", 3)});

    agent.prompt("prompt").get();
    agent.waitForIdle();

    REQUIRE(provider->callCount() == 1);
    const auto contexts = provider->contexts();
    REQUIRE(contexts[0].messages.size() == 3);
    CHECK(provider->callCount() == 1);
}

TEST_CASE("follow-up messages revive the loop after it would stop") {
    const ai::Model model = testModel();
    auto provider = std::make_shared<ScriptedProvider>(std::vector<std::vector<ai::AssistantMessageEvent>>{
        textResponse(model, "first"),
        textResponse(model, "second"),
    });

    agent::Agent agent(baseConfig(model, provider), agent::AgentOptions{});
    Recorder recorder;
    subscribe(agent, recorder);

    agent.followUp(agent::AgentMessage{userMessage("follow-up", 2)});
    agent.prompt("prompt").get();
    agent.waitForIdle();

    CHECK(provider->callCount() == 2);
    const auto contexts = provider->contexts();
    REQUIRE(contexts.size() == 2);
    REQUIRE(contexts[1].messages.size() == 3);
    CHECK(std::holds_alternative<ai::UserMessage>(contexts[1].messages[2]));
    CHECK(pi::test_support::countEvents(recorder.events, "agent_end") == 1);
    CHECK(pi::test_support::eventName(recorder.events.back()) == "agent_end");
}

TEST_CASE("custom steering hook is polled at each drain point") {
    const ai::Model model = testModel();
    auto provider = std::make_shared<ScriptedProvider>(std::vector<std::vector<ai::AssistantMessageEvent>>{
        textResponse(model, "first"),
        textResponse(model, "second"),
    });

    int polls = 0;
    agent::AgentLoopConfig config = baseConfig(model, provider);
    config.getSteeringMessages = [&polls]() {
        ++polls;
        if (polls == 2) return std::vector<agent::AgentMessage>{agent::AgentMessage{userMessage("hook-steer", 2)}};
        return std::vector<agent::AgentMessage>{};
    };

    agent::Agent agent(config, agent::AgentOptions{});
    agent.prompt("prompt").get();
    agent.waitForIdle();

    CHECK(provider->callCount() == 2);
    REQUIRE(provider->contexts()[0].messages.size() == 1);
    REQUIRE(provider->contexts()[1].messages.size() == 3);
}

TEST_CASE("continueRun uses queued steering as the next prompt") {
    const ai::Model model = testModel();
    auto provider = std::make_shared<ScriptedProvider>(
        std::vector<std::vector<ai::AssistantMessageEvent>>{textResponse(model, "continued")});

    agent::AgentOptions options;
    options.initialMessages = {
        agent::AgentMessage{userMessage("hello", 1)},
        agent::AgentMessage{assistantMessage(model, {pi::test_support::textContent("earlier")})},
    };
    agent::Agent agent(baseConfig(model, provider), options);

    agent.steer(agent::AgentMessage{userMessage("steer", 2)});
    auto future = agent.continueRun();
    future.get();
    agent.waitForIdle();

    REQUIRE(provider->callCount() == 1);
    REQUIRE(provider->contexts()[0].messages.size() == 3);
    CHECK(agent.state().messages.size() == 4);
}

TEST_CASE("continueRun from a user message runs a continuation without prompt events") {
    const ai::Model model = testModel();
    auto provider = std::make_shared<ScriptedProvider>(
        std::vector<std::vector<ai::AssistantMessageEvent>>{textResponse(model, "answer")});

    agent::AgentOptions options;
    options.initialMessages = {agent::AgentMessage{userMessage("hello", 1)}};
    agent::Agent agent(baseConfig(model, provider), options);

    Recorder recorder;
    subscribe(agent, recorder);

    agent.continueRun().get();
    agent.waitForIdle();

    REQUIRE(!recorder.events.empty());
    CHECK(eventName(recorder.events[0]) == "agent_start");
    CHECK(eventName(recorder.events[1]) == "turn_start");
    CHECK(pi::test_support::countEvents(recorder.events, "message_start") == 1);
    CHECK(agent.state().messages.size() == 2);
}

TEST_CASE("continueRun rejects an empty transcript and an assistant tail without queues") {
    const ai::Model model = testModel();
    auto provider = std::make_shared<ScriptedProvider>(std::vector<std::vector<ai::AssistantMessageEvent>>{});

    {
        agent::Agent agent(baseConfig(model, provider), agent::AgentOptions{});
        CHECK_THROWS_AS(agent.continueRun(), std::logic_error);
    }

    {
        agent::AgentOptions options;
        options.initialMessages = {
            agent::AgentMessage{userMessage("hello", 1)},
            agent::AgentMessage{assistantMessage(model, {pi::test_support::textContent("done")})},
        };
        agent::Agent agent(baseConfig(model, provider), options);
        CHECK_THROWS_AS(agent.continueRun(), std::logic_error);
    }
}

TEST_CASE("reset clears transcript and queues without aborting semantics") {
    const ai::Model model = testModel();
    auto provider = std::make_shared<ScriptedProvider>(
        std::vector<std::vector<ai::AssistantMessageEvent>>{textResponse(model, "done")});

    agent::Agent agent(baseConfig(model, provider), agent::AgentOptions{});
    agent.steer(agent::AgentMessage{userMessage("queued", 2)});
    agent.prompt("prompt").get();
    agent.waitForIdle();

    REQUIRE(!agent.state().messages.empty());
    agent.reset();
    CHECK(agent.state().messages.empty());
    CHECK_FALSE(agent.state().errorMessage.has_value());
}

TEST_CASE("concurrent steering and follow-ups drain once at distinct turn boundaries") {
    for (const auto mode : {agent::QueueMode::OneAtATime, agent::QueueMode::All}) {
        const auto model = testModel();
        const bool all = mode == agent::QueueMode::All;
        auto provider = std::make_shared<ScriptedProvider>(
            std::vector<std::vector<ai::AssistantMessageEvent>>(all ? 4 : 6, textResponse(model, "ok")));
        agent::AgentOptions options;
        options.steeringMode = options.followUpMode = mode;
        agent::Agent run(baseConfig(model, provider), options);
        int turns = 0;
        run.subscribe([&](const agent::AgentEvent& event) {
            if (std::holds_alternative<agent::EvTurnEnd>(event) && ++turns == 1) {
                std::thread steering([&] {
                    run.steer(userMessage("s1"));
                    run.steer(userMessage("s2"));
                });
                std::thread follow([&] {
                    run.followUp(userMessage("f1"));
                    run.followUp(userMessage("f2"));
                });
                steering.join();
                follow.join();
            }
            if (std::holds_alternative<agent::EvAgentEnd>(event) && turns == (all ? 3 : 5)) {
                run.followUp(userMessage("next"));
            }
        });
        run.prompt("prompt").get();
        const auto contexts = provider->contexts();
        const std::vector<std::string> expected{"prompt", "s1", "s2", "f1", "f2"};
        REQUIRE(contexts.size() == (all ? 3 : 5));
        for (std::size_t i = 0; i < contexts.size(); ++i) {
            std::vector<std::string> users;
            for (const auto& message : contexts[i].messages) {
                if (const auto* user = std::get_if<ai::UserMessage>(&message)) users.push_back(textOf(*user));
            }
            const auto count = 1 + i * (all ? 2 : 1);
            CHECK(users == std::vector<std::string>(expected.begin(), expected.begin() + count));
        }
        // A follow-up queued from agent_end belongs to the next run.
        run.continueRun().get();
        const auto resumed = provider->contexts();
        REQUIRE(resumed.size() == contexts.size() + 1);
        CHECK(textOf(std::get<ai::UserMessage>(resumed.back().messages.back())) == "next");
    }
}
