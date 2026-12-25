#include <doctest/doctest.h>

#include <pi/agent/agent.hpp>
#include <pi/agent/events.hpp>
#include <pi/agent/message.hpp>

#include <pi/ai/event_stream.hpp>
#include <pi/ai/events.hpp>
#include <pi/ai/message.hpp>
#include <pi/ai/provider.hpp>

#include <nlohmann/json.hpp>

#include <memory>
#include <string>
#include <type_traits>
#include <variant>
#include <vector>

namespace {

class ConsumerProvider final : public pi::ai::Provider {
public:
    explicit ConsumerProvider(std::vector<std::vector<pi::ai::AssistantMessageEvent>> responses)
        : responses_(std::move(responses)) {}

    pi::ai::AssistantMessageEventStream stream(const pi::ai::Model&,
                                               const pi::ai::Context&,
                                               const pi::ai::StreamOptions&) override {
        auto stream = pi::ai::createAssistantMessageEventStream();
        if (next_ < responses_.size()) {
            for (const auto& event : responses_[next_++]) stream.push(event);
            return stream;
        }
        pi::ai::EvError error;
        error.reason = pi::ai::StopReason::Error;
        error.error.stopReason = pi::ai::StopReason::Error;
        error.error.errorMessage = "no response";
        stream.push(error);
        return stream;
    }

private:
    std::vector<std::vector<pi::ai::AssistantMessageEvent>> responses_;
    std::size_t next_ = 0;
};

class EchoTool final : public pi::agent::AgentTool {
public:
    std::string name() const override { return "echo"; }
    std::string label() const override { return "Echo"; }
    std::string description() const override { return "Echo a value"; }
    nlohmann::json parameters() const override {
        return nlohmann::json{{"type", "object"},
                              {"properties", {{"value", {{"type", "string"}}}}},
                              {"required", {"value"}}};
    }

    pi::agent::AgentToolResult execute(
        const pi::agent::AgentToolCallContext& context,
        const pi::ai::CancellationToken&,
        const pi::agent::AgentToolUpdateCallback&) override {
        pi::ai::TextContent text;
        text.text = context.args.at("value").get<std::string>();

        pi::agent::AgentToolResult result;
        result.content = {pi::ai::ContentBlock{text}};
        result.details = nlohmann::json::object();
        return result;
    }
};

pi::ai::Model consumerModel() {
    pi::ai::Model model;
    model.id = "consumer-model";
    model.api = "openai-completions";
    model.provider = "consumer";
    return model;
}

std::vector<pi::ai::AssistantMessageEvent> textResponse(const pi::ai::Model& model,
                                                        const std::string& text) {
    pi::ai::AssistantMessage partial;
    partial.api = model.api;
    partial.provider = model.provider;
    partial.model = model.id;

    pi::ai::TextContent content;
    content.text = text;
    partial.content = {pi::ai::ContentBlock{content}};

    pi::ai::EvStart start;
    start.partial = partial;
    start.partial.content.clear();

    pi::ai::EvTextStart textStart;
    textStart.partial = partial;

    pi::ai::EvDone done;
    done.message = partial;

    return {start, textStart, done};
}

std::vector<pi::ai::AssistantMessageEvent> toolCallResponse(const pi::ai::Model& model) {
    pi::ai::ToolCall call;
    call.id = "call-1";
    call.name = "echo";
    call.arguments = {{"value", "hello"}};

    pi::ai::AssistantMessage partial;
    partial.api = model.api;
    partial.provider = model.provider;
    partial.model = model.id;
    partial.stopReason = pi::ai::StopReason::ToolUse;
    partial.content = {pi::ai::ContentBlock{call}};

    pi::ai::EvStart start;
    start.partial = partial;
    start.partial.content.clear();

    pi::ai::EvToolCallStart callStart;
    callStart.partial = partial;

    pi::ai::EvToolCallEnd callEnd;
    callEnd.toolCall = call;
    callEnd.partial = partial;

    pi::ai::EvDone done;
    done.message = partial;
    done.reason = pi::ai::StopReason::ToolUse;

    return {start, callStart, callEnd, done};
}

} // namespace

TEST_CASE("agent sdk is independently consumable") {
    pi::ai::UserMessage user;
    user.content = std::string("hello");

    pi::agent::AgentMessage message = user;
    CHECK(std::holds_alternative<pi::ai::UserMessage>(message));

    pi::agent::EvAgentStart start;
    pi::agent::AgentEvent event = start;
    nlohmann::json j = event;
    CHECK(j.at("type") == "agent_start");

    const auto model = consumerModel();
    auto provider = std::make_shared<ConsumerProvider>(
        std::vector<std::vector<pi::ai::AssistantMessageEvent>>{
            toolCallResponse(model),
            textResponse(model, "done"),
        });

    pi::agent::AgentLoopConfig config;
    config.model = model;
    config.provider = provider;
    config.tools = {std::make_shared<EchoTool>()};

    pi::agent::Agent agent(config);
    std::vector<std::string> eventTypes;
    agent.subscribe([&eventTypes](const pi::agent::AgentEvent& agentEvent) {
        eventTypes.push_back(std::visit(
            [](const auto& value) -> std::string {
                using T = std::decay_t<decltype(value)>;
                if constexpr (std::is_same_v<T, pi::agent::EvAgentEnd>) return "agent_end";
                if constexpr (std::is_same_v<T, pi::agent::EvToolExecutionEnd>) return "tool_execution_end";
                return "other";
            },
            agentEvent));
    });

    agent.prompt("echo hello").get();
    agent.waitForIdle();

    const auto state = agent.state();
    REQUIRE(state.messages.size() == 4);
    CHECK(std::holds_alternative<pi::ai::ToolResultMessage>(state.messages[2]));
    CHECK(std::get<pi::ai::ToolResultMessage>(state.messages[2]).toolName == "echo");
    CHECK(std::holds_alternative<pi::ai::AssistantMessage>(state.messages.back()));
    CHECK(std::get<pi::ai::AssistantMessage>(state.messages.back()).content.size() == 1);
    CHECK(eventTypes.front() == "other");
    CHECK(eventTypes.back() == "agent_end");
}

TEST_CASE("switchModel commits only while idle and keeps the Agent, tools, queues and transcript") {
    using namespace pi;
    agent::AgentLoopConfig current;
    current.model = consumerModel();
    current.apiKey = "old-key";
    current.headers["X-Old"] = "old-header";
    current.systemPrompt = "preserve";
    current.tools.push_back(std::make_shared<EchoTool>());
    current.provider = std::make_shared<ConsumerProvider>(
        std::vector<std::vector<ai::AssistantMessageEvent>>{textResponse(current.model, "old response")});
    agent::Agent runtime(current);
    agent::AgentLoopConfig next;
    next.model = current.model;
    next.model.api = "anthropic-messages";
    next.model.provider = "new";
    next.model.compat.forceAdaptiveThinking = true;
    next.inference.thinkingEnabled = true;
    next.inference.reasoningEffort = "high";
    next.headers["X-New"] = "new-header";
    int requests = 0;
    bool bound = false;
    std::string key = "new-key";
    next.getApiKey = [&](const std::string& provider) {
        if (provider != "new" || key.empty()) throw std::invalid_argument("key unavailable");
        return key;
    };
    next.streamFn = [&](const ai::Model& model, const ai::Context& ctx, const ai::StreamOptions& options) {
        ++requests;
        bound = model.provider == "new" && options.apiKey == "rotated" &&
                model.compat.forceAdaptiveThinking && options.inference.thinkingEnabled.value_or(false) &&
                options.inference.reasoningEffort == "high" && options.headers == next.headers && ctx.systemPrompt == "preserve" &&
                ctx.messages.size() == 3 && ctx.tools.size() == 1;
        auto stream = ai::createAssistantMessageEventStream();
        for (auto& ev : textResponse(model, "new response")) stream.push(ev);
        return stream;
    };
    int starts = 0, rejected = 0, commits = 0;
    runtime.subscribe([&](const agent::AgentEvent& ev) {
        if (!std::holds_alternative<agent::EvAgentStart>(ev)) return;
        ++starts;
        try { runtime.switchModel(next); } catch (const std::logic_error&) { ++rejected; }
    });
    runtime.prompt("first").get();
    key.clear();
    auto save = [&](const ai::Model&) { ++commits; };
    CHECK_THROWS_AS(runtime.switchModel(next, save), std::invalid_argument);
    CHECK(commits == 0);
    key = "new-key";
    CHECK_THROWS_AS(runtime.switchModel(next, [](const ai::Model&) {
        throw std::runtime_error("cannot append");
    }), std::runtime_error);
    CHECK(runtime.state().model.provider == "consumer");
    ai::UserMessage queued;
    queued.content = "queued";
    runtime.followUp(queued);
    runtime.switchModel(next, [&](const ai::Model& model) {
        CHECK(runtime.state().model.provider == "consumer");
        CHECK(model.provider == "new");
        CHECK_THROWS_AS(runtime.switchModel(next), std::logic_error);
        CHECK_THROWS_AS(runtime.prompt("too early"), std::logic_error);
        CHECK_THROWS_AS(runtime.continueRun(), std::logic_error);
        ++commits;
    });
    CHECK(commits == 1);
    CHECK(runtime.state().messages.size() == 2);
    key = "rotated";
    runtime.continueRun().get();
    CHECK(starts == 2);
    CHECK(rejected == 2);
    CHECK(requests == 1);
    CHECK(bound);
    CHECK(runtime.state().messages.size() == 4);
    CHECK(runtime.state().model.provider == "new");
}
