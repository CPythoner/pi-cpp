#include <doctest/doctest.h>

#include "../support/agent_test_support.hpp"

#include <pi/agent/agent.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

namespace {

namespace agent = pi::agent;
namespace ai = pi::ai;
using pi::test_support::FakeTool;
using pi::test_support::ScriptedProvider;
using pi::test_support::eventName;
using pi::test_support::testModel;
using pi::test_support::textResponse;
using pi::test_support::toolCall;
using pi::test_support::toolCallResponse;
using pi::test_support::toolResult;

struct Recorder {
    std::vector<agent::AgentEvent> events;
    std::vector<std::string> toolResultOrder;
};

agent::AgentLoopConfig baseConfig(const ai::Model& model, std::shared_ptr<ai::Provider> provider) {
    agent::AgentLoopConfig config;
    config.model = model;
    config.provider = std::move(provider);
    return config;
}

std::shared_ptr<FakeTool> simpleTool(std::string name,
                                     pi::test_support::FakeTool::Handler handler,
                                     agent::ToolExecutionMode mode = agent::ToolExecutionMode::Parallel) {
    return std::make_shared<FakeTool>(std::move(name), std::move(handler),
                                      nlohmann::json{{"type", "object"}}, mode);
}

std::vector<std::string> toolResultIds(const std::vector<agent::AgentEvent>& events) {
    std::vector<std::string> ids;
    for (const auto& event : events) {
        if (const auto* end = std::get_if<agent::EvMessageEnd>(&event)) {
            if (const auto* result = std::get_if<ai::ToolResultMessage>(&end->message)) {
                ids.push_back(result->toolCallId);
            }
        }
    }
    return ids;
}

std::vector<std::string> toolStartIds(const std::vector<agent::AgentEvent>& events) {
    std::vector<std::string> ids;
    for (const auto& event : events) {
        if (const auto* start = std::get_if<agent::EvToolExecutionStart>(&event)) {
            ids.push_back(start->toolCallId);
        }
    }
    return ids;
}

std::vector<std::string> toolEndIds(const std::vector<agent::AgentEvent>& events) {
    std::vector<std::string> ids;
    for (const auto& event : events) {
        if (const auto* end = std::get_if<agent::EvToolExecutionEnd>(&event)) {
            ids.push_back(end->toolCallId);
        }
    }
    return ids;
}

} // namespace

TEST_CASE("parallel tool batch preserves source order for start and result messages") {
    const ai::Model model = testModel();
    const auto calls = std::vector<ai::ToolCall>{
        toolCall("c1", "slow", nlohmann::json::object()),
        toolCall("c2", "slow", nlohmann::json::object()),
        toolCall("c3", "slow", nlohmann::json::object()),
    };
    auto provider = std::make_shared<ScriptedProvider>(std::vector<std::vector<ai::AssistantMessageEvent>>{
        toolCallResponse(model, calls),
        textResponse(model, "finished"),
    });

    std::atomic<int> active{0};
    std::atomic<int> maxActive{0};
    auto handler = [&active, &maxActive](const agent::AgentToolCallContext& context,
                                         const ai::CancellationToken&,
                                         const agent::AgentToolUpdateCallback&) {
        const int current = active.fetch_add(1) + 1;
        int observed = maxActive.load();
        while (current > observed && !maxActive.compare_exchange_weak(observed, current)) {
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
        active.fetch_sub(1);
        return toolResult(context.toolCallId);
    };

    auto tool = simpleTool("slow", handler);

    agent::AgentLoopConfig config = baseConfig(model, provider);
    config.tools = {tool};

    agent::Agent agent(config, agent::AgentOptions{});
    Recorder recorder;
    agent.subscribe([&recorder](const agent::AgentEvent& event) { recorder.events.push_back(event); });

    agent.prompt("run").get();
    agent.waitForIdle();

    CHECK(toolStartIds(recorder.events) == std::vector<std::string>{"c1", "c2", "c3"});
    CHECK(toolResultIds(recorder.events) == std::vector<std::string>{"c1", "c2", "c3"});
    CHECK(toolEndIds(recorder.events).size() == 3);
    CHECK(tool->executeCount() == 3);
    CHECK(maxActive.load() >= 2);
    CHECK(provider->callCount() == 2);
}

TEST_CASE("a sequential tool forces the whole batch to execute sequentially") {
    const ai::Model model = testModel();
    auto provider = std::make_shared<ScriptedProvider>(std::vector<std::vector<ai::AssistantMessageEvent>>{
        toolCallResponse(model,
                         {toolCall("c1", "parallel", nlohmann::json::object()),
                          toolCall("c2", "serial", nlohmann::json::object())}),
        textResponse(model, "finished"),
    });

    std::atomic<int> active{0};
    std::atomic<int> maxActive{0};
    auto handler = [&active, &maxActive](const agent::AgentToolCallContext&,
                                         const ai::CancellationToken&,
                                         const agent::AgentToolUpdateCallback&) {
        const int current = active.fetch_add(1) + 1;
        maxActive.store(std::max(maxActive.load(), current));
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        active.fetch_sub(1);
        return toolResult("ok");
    };

    auto parallelTool = simpleTool("parallel", handler);
    auto serialTool = simpleTool("serial", handler, agent::ToolExecutionMode::Sequential);

    agent::AgentLoopConfig config = baseConfig(model, provider);
    config.tools = {parallelTool, serialTool};

    agent::Agent agent(config, agent::AgentOptions{});
    agent.prompt("run").get();
    agent.waitForIdle();

    CHECK(maxActive.load() == 1);
    CHECK(provider->callCount() == 2);
}

TEST_CASE("sequential toolExecution config serializes a batch") {
    const ai::Model model = testModel();
    auto provider = std::make_shared<ScriptedProvider>(std::vector<std::vector<ai::AssistantMessageEvent>>{
        toolCallResponse(model,
                         {toolCall("c1", "echo", nlohmann::json::object()),
                          toolCall("c2", "echo", nlohmann::json::object())}),
        textResponse(model, "finished"),
    });

    std::atomic<int> active{0};
    std::atomic<int> maxActive{0};
    auto tool = simpleTool("echo", [&active, &maxActive](const agent::AgentToolCallContext&,
                                                          const ai::CancellationToken&,
                                                          const agent::AgentToolUpdateCallback&) {
        const int current = active.fetch_add(1) + 1;
        maxActive.store(std::max(maxActive.load(), current));
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        active.fetch_sub(1);
        return toolResult("ok");
    });

    agent::AgentLoopConfig config = baseConfig(model, provider);
    config.tools = {tool};
    config.toolExecution = agent::ToolExecutionMode::Sequential;

    agent::Agent agent(config, agent::AgentOptions{});
    agent.prompt("run").get();
    agent.waitForIdle();

    CHECK(maxActive.load() == 1);
}

TEST_CASE("validation failures become error tool results without executing the tool") {
    const ai::Model model = testModel();
    auto provider = std::make_shared<ScriptedProvider>(std::vector<std::vector<ai::AssistantMessageEvent>>{
        toolCallResponse(model, {toolCall("c1", "echo", nlohmann::json{{"other", "x"}})}),
        textResponse(model, "finished"),
    });

    auto tool = std::make_shared<FakeTool>(
        "echo",
        [](const agent::AgentToolCallContext&,
           const ai::CancellationToken&,
           const agent::AgentToolUpdateCallback&) { return toolResult("should not run"); },
        nlohmann::json{{"type", "object"},
                       {"properties", {{"value", {{"type", "string"}}}}},
                       {"required", {"value"}}});

    agent::AgentLoopConfig config = baseConfig(model, provider);
    config.tools = {tool};

    agent::Agent agent(config, agent::AgentOptions{});
    Recorder recorder;
    agent.subscribe([&recorder](const agent::AgentEvent& event) { recorder.events.push_back(event); });

    agent.prompt("run").get();
    agent.waitForIdle();

    CHECK(tool->executeCount() == 0);
    const auto contexts = provider->contexts();
    REQUIRE(contexts.size() == 2);
    const auto& result = std::get<ai::ToolResultMessage>(contexts[1].messages.back());
    CHECK(result.isError);
    REQUIRE(!result.content.empty());
    const std::string text = std::get<ai::TextContent>(result.content[0]).text;
    CHECK(text.find("Validation failed for tool \"echo\"") != std::string::npos);
    CHECK(text.find("value") != std::string::npos);
}

TEST_CASE("beforeToolCall can block a tool call with a reason") {
    const ai::Model model = testModel();
    auto provider = std::make_shared<ScriptedProvider>(std::vector<std::vector<ai::AssistantMessageEvent>>{
        toolCallResponse(model, {toolCall("c1", "echo", nlohmann::json::object())}),
        textResponse(model, "finished"),
    });

    auto tool = simpleTool("echo", [](const agent::AgentToolCallContext&,
                                      const ai::CancellationToken&,
                                      const agent::AgentToolUpdateCallback&) {
        return toolResult("should not run");
    });

    agent::AgentLoopConfig config = baseConfig(model, provider);
    config.tools = {tool};
    config.beforeToolCall = [](const agent::BeforeToolCallContext&,
                               const ai::CancellationToken&) {
        agent::BeforeToolCallDecision decision;
        decision.block = true;
        decision.reason = "blocked by policy";
        return std::optional<agent::BeforeToolCallDecision>(decision);
    };

    agent::Agent agent(config, agent::AgentOptions{});
    agent.prompt("run").get();
    agent.waitForIdle();

    CHECK(tool->executeCount() == 0);
    const auto contexts = provider->contexts();
    const auto& result = std::get<ai::ToolResultMessage>(contexts[1].messages.back());
    CHECK(result.isError);
    CHECK(std::get<ai::TextContent>(result.content[0]).text == "blocked by policy");
}

TEST_CASE("tool exceptions become error tool results") {
    const ai::Model model = testModel();
    auto provider = std::make_shared<ScriptedProvider>(std::vector<std::vector<ai::AssistantMessageEvent>>{
        toolCallResponse(model, {toolCall("c1", "boom", nlohmann::json::object())}),
        textResponse(model, "finished"),
    });

    auto tool = simpleTool("boom", [](const agent::AgentToolCallContext&,
                                      const ai::CancellationToken&,
                                      const agent::AgentToolUpdateCallback&) -> agent::AgentToolResult {
        throw std::runtime_error("tool exploded");
    });

    agent::AgentLoopConfig config = baseConfig(model, provider);
    config.tools = {tool};

    agent::Agent agent(config, agent::AgentOptions{});
    agent.prompt("run").get();
    agent.waitForIdle();

    const auto contexts = provider->contexts();
    const auto& result = std::get<ai::ToolResultMessage>(contexts[1].messages.back());
    CHECK(result.isError);
    CHECK(std::get<ai::TextContent>(result.content[0]).text == "tool exploded");
}

TEST_CASE("afterToolCall overrides content, error state and terminate") {
    const ai::Model model = testModel();
    auto provider = std::make_shared<ScriptedProvider>(std::vector<std::vector<ai::AssistantMessageEvent>>{
        toolCallResponse(model, {toolCall("c1", "echo", nlohmann::json::object())}),
    });

    auto tool = simpleTool("echo", [](const agent::AgentToolCallContext&,
                                      const ai::CancellationToken&,
                                      const agent::AgentToolUpdateCallback&) {
        return toolResult("original");
    });

    agent::AgentLoopConfig config = baseConfig(model, provider);
    config.tools = {tool};
    config.afterToolCall = [](const agent::AfterToolCallContext&,
                              const ai::CancellationToken&) {
        agent::AfterToolCallOverride override;
        override.content = std::vector<ai::ContentBlock>{ai::ContentBlock{
            pi::test_support::textContent("overridden")}};
        override.isError = true;
        override.terminate = true;
        return std::optional<agent::AfterToolCallOverride>(override);
    };

    agent::Agent agent(config, agent::AgentOptions{});
    agent.prompt("run").get();
    agent.waitForIdle();

    CHECK(provider->callCount() == 1);
    const auto state = agent.state();
    REQUIRE(state.messages.size() == 3);
    const auto& toolResultMessage = std::get<ai::ToolResultMessage>(state.messages[2]);
    CHECK(toolResultMessage.isError);
    CHECK(std::get<ai::TextContent>(toolResultMessage.content[0]).text == "overridden");
}

TEST_CASE("a missing tool produces an error result") {
    const ai::Model model = testModel();
    auto provider = std::make_shared<ScriptedProvider>(std::vector<std::vector<ai::AssistantMessageEvent>>{
        toolCallResponse(model, {toolCall("c1", "unknown", nlohmann::json::object())}),
        textResponse(model, "finished"),
    });

    agent::Agent agent(baseConfig(model, provider), agent::AgentOptions{});
    agent.prompt("run").get();
    agent.waitForIdle();

    const auto contexts = provider->contexts();
    const auto& result = std::get<ai::ToolResultMessage>(contexts[1].messages.back());
    CHECK(result.isError);
    CHECK(std::get<ai::TextContent>(result.content[0]).text == "Tool unknown not found");
}

TEST_CASE("terminate only stops the loop when every tool result requests it") {
    const ai::Model model = testModel();
    const auto calls = std::vector<ai::ToolCall>{
        toolCall("c1", "stop", nlohmann::json::object()),
        toolCall("c2", "stop", nlohmann::json::object()),
    };

    {
        auto provider = std::make_shared<ScriptedProvider>(
            std::vector<std::vector<ai::AssistantMessageEvent>>{toolCallResponse(model, calls)});
        auto tool = simpleTool("stop", [](const agent::AgentToolCallContext&,
                                          const ai::CancellationToken&,
                                          const agent::AgentToolUpdateCallback&) {
            return toolResult("done", true);
        });

        agent::AgentLoopConfig config = baseConfig(model, provider);
        config.tools = {tool};
        agent::Agent agent(config, agent::AgentOptions{});
        agent.prompt("run").get();
        agent.waitForIdle();
        CHECK(provider->callCount() == 1);
    }

    {
        auto provider = std::make_shared<ScriptedProvider>(std::vector<std::vector<ai::AssistantMessageEvent>>{
            toolCallResponse(model, calls),
            textResponse(model, "finished"),
        });
        auto tool = simpleTool("stop", [](const agent::AgentToolCallContext& context,
                                          const ai::CancellationToken&,
                                          const agent::AgentToolUpdateCallback&) {
            return toolResult("done", context.toolCallId == "c1");
        });

        agent::AgentLoopConfig config = baseConfig(model, provider);
        config.tools = {tool};
        agent::Agent agent(config, agent::AgentOptions{});
        agent.prompt("run").get();
        agent.waitForIdle();
        CHECK(provider->callCount() == 2);
    }
}

TEST_CASE("tool updates are forwarded as tool_execution_update events") {
    const ai::Model model = testModel();
    auto provider = std::make_shared<ScriptedProvider>(std::vector<std::vector<ai::AssistantMessageEvent>>{
        toolCallResponse(model, {toolCall("c1", "progress", nlohmann::json::object())}),
        textResponse(model, "finished"),
    });

    auto tool = simpleTool("progress", [](const agent::AgentToolCallContext&,
                                          const ai::CancellationToken&,
                                          const agent::AgentToolUpdateCallback& onUpdate) {
        onUpdate(toolResult("half"));
        onUpdate(toolResult("all"));
        return toolResult("all");
    });

    agent::AgentLoopConfig config = baseConfig(model, provider);
    config.tools = {tool};

    agent::Agent agent(config, agent::AgentOptions{});
    std::vector<nlohmann::json> partials;
    agent.subscribe([&partials](const agent::AgentEvent& event) {
        if (const auto* update = std::get_if<agent::EvToolExecutionUpdate>(&event)) {
            partials.push_back(update->partialResult);
        }
    });

    agent.prompt("run").get();
    agent.waitForIdle();

    REQUIRE(partials.size() == 2);
    CHECK(partials[0].at("content")[0].at("text") == "half");
    CHECK(partials[1].at("content")[0].at("text") == "all");
}

TEST_CASE("parallel progress and reverse completions run on the agent thread") {
    const auto model = testModel();
    const auto args = nlohmann::json::object();
    auto provider = std::make_shared<ScriptedProvider>(std::vector<std::vector<ai::AssistantMessageEvent>>{
        toolCallResponse(model, {toolCall("first", "work", args), toolCall("second", "work", args)}),
        textResponse(model, "done"),
    });
    std::promise<void> secondEnd;
    auto ready = secondEnd.get_future();
    std::atomic<bool> timedOut{false};
    auto config = baseConfig(model, provider);
    config.tools = {simpleTool("work", [&](const agent::AgentToolCallContext& ctx,
                                           const ai::CancellationToken&,
                                           const agent::AgentToolUpdateCallback& update) {
        if (ctx.toolCallId == "first") {
            timedOut = ready.wait_for(std::chrono::seconds(3)) != std::future_status::ready;
        }
        update(toolResult(ctx.toolCallId));
        return toolResult(ctx.toolCallId);
    })};

    agent::Agent run(config);
    Recorder recorder;
    std::thread::id runThread;
    int offThread = 0;
    int rejectedWaits = 0;
    std::string listeners;
    auto isToolEvent = [](const agent::AgentEvent& event) {
        return std::holds_alternative<agent::EvToolExecutionUpdate>(event) ||
               std::holds_alternative<agent::EvToolExecutionEnd>(event);
    };
    run.subscribe([&](const agent::AgentEvent& event) {
        recorder.events.push_back(event);
        if (std::holds_alternative<agent::EvAgentStart>(event)) runThread = std::this_thread::get_id();
        if (!isToolEvent(event)) return;
        listeners += 'a';
        if (std::this_thread::get_id() != runThread) {
            ++offThread;
        } else {
            try {
                run.waitForIdle();
            } catch (const std::logic_error&) {
                ++rejectedWaits;
            }
        }
        const auto* end = std::get_if<agent::EvToolExecutionEnd>(&event);
        if (end && end->toolCallId == "second") secondEnd.set_value();
    });
    run.subscribe([&](const agent::AgentEvent& event) {
        if (isToolEvent(event)) listeners += 'b';
    });

    run.prompt("run").get();
    CHECK_FALSE(timedOut.load());
    CHECK(offThread == 0);
    CHECK(rejectedWaits == 4);
    CHECK(listeners == "abababab");
    CHECK(toolEndIds(recorder.events) == std::vector<std::string>{"second", "first"});
    CHECK(toolResultIds(recorder.events) == std::vector<std::string>{"first", "second"});
}

TEST_CASE("a failing progress listener cancels the batch and the next run is usable") {
    const auto model = testModel();
    auto provider = std::make_shared<ScriptedProvider>(std::vector<std::vector<ai::AssistantMessageEvent>>{
        toolCallResponse(model, {toolCall("c1", "work", nlohmann::json::object())}),
        textResponse(model, "recovered"),
    });
    std::atomic<bool> cancelled{false};
    auto config = baseConfig(model, provider);
    SUBCASE("parallel") { config.toolExecution = agent::ToolExecutionMode::Parallel; }
    SUBCASE("sequential") { config.toolExecution = agent::ToolExecutionMode::Sequential; }
    config.tools = {simpleTool("work", [&](const agent::AgentToolCallContext&,
                                           const ai::CancellationToken& signal,
                                           const agent::AgentToolUpdateCallback& update) {
        update(toolResult("working"));
        cancelled = signal.wait_for(std::chrono::seconds(3));
        return toolResult("done");
    })};
    agent::Agent run(config);
    run.subscribe([](const agent::AgentEvent& event) {
        if (std::holds_alternative<agent::EvToolExecutionUpdate>(event)) {
            throw std::runtime_error("progress listener failed");
        }
    });
    run.prompt("run").get();
    CHECK(cancelled.load());
    REQUIRE(run.state().errorMessage == "progress listener failed");
    CHECK(provider->callCount() == 1);
    run.prompt("retry").get();
    CHECK_FALSE(run.state().errorMessage.has_value());
    CHECK(provider->callCount() == 2);
}

TEST_CASE("an unsupported tool schema cannot trigger execution") {
    const auto model = testModel();
    auto provider = std::make_shared<ScriptedProvider>(std::vector<std::vector<ai::AssistantMessageEvent>>{
        toolCallResponse(model, {toolCall("bad-id", "unsafe", nlohmann::json::object())}),
        textResponse(model, "handled"),
    });
    auto tool = std::make_shared<FakeTool>("unsafe",
        [](const agent::AgentToolCallContext&, const ai::CancellationToken&,
           const agent::AgentToolUpdateCallback&) { return toolResult("unexpected"); },
        nlohmann::json{{"type", "object"}, {"$ref", "#"}});
    auto config = baseConfig(model, provider);
    config.tools = {tool};
    agent::Agent run(config);
    run.prompt("run").get();
    CHECK(tool->executeCount() == 0);
    const auto contexts = provider->contexts();
    REQUIRE(contexts.size() == 2);
    const auto& result = std::get<ai::ToolResultMessage>(contexts.back().messages.back());
    CHECK(result.toolCallId == "bad-id");
    CHECK(result.isError);
}

TEST_CASE("sequential tools dispatch helper-thread progress on the run thread") {
    const auto model = testModel();
    const auto args = nlohmann::json::object();
    auto provider = std::make_shared<ScriptedProvider>(std::vector<std::vector<ai::AssistantMessageEvent>>{
        toolCallResponse(model, {toolCall("one", "work", args), toolCall("two", "work", args)}),
        textResponse(model, "done"),
    });
    auto config = baseConfig(model, provider);
    config.toolExecution = agent::ToolExecutionMode::Sequential;
    agent::AgentToolUpdateCallback late;
    config.tools = {simpleTool("work", [&](const agent::AgentToolCallContext& call,
                                           const ai::CancellationToken&,
                                           const agent::AgentToolUpdateCallback& update) {
        if (late) late(toolResult("stale"));
        late = update;
        std::thread helper([&] { update(toolResult(call.toolCallId)); });
        helper.join();
        return toolResult("ok");
    })};
    agent::Agent run(config);
    std::thread::id runThread;
    int offThread = 0;
    std::vector<std::string> order;
    run.subscribe([&](const agent::AgentEvent& event) {
        if (std::holds_alternative<agent::EvAgentStart>(event)) runThread = std::this_thread::get_id();
        if (const auto* update = std::get_if<agent::EvToolExecutionUpdate>(&event)) {
            if (std::this_thread::get_id() != runThread) ++offThread;
            order.push_back("update:" + update->toolCallId);
        }
        if (const auto* end = std::get_if<agent::EvToolExecutionEnd>(&event))
            order.push_back("end:" + end->toolCallId);
    });
    run.prompt("run").get();
    late(toolResult("stale"));
    CHECK(offThread == 0);
    CHECK(order == std::vector<std::string>{"update:one", "end:one", "update:two", "end:two"});
}
