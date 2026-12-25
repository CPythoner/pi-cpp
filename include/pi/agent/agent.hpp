#pragma once

#include <pi/agent/events.hpp>
#include <pi/agent/message.hpp>
#include <pi/agent/queue_mode.hpp>
#include <pi/agent/tool.hpp>

#include <pi/ai/cancellation.hpp>
#include <pi/ai/provider.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace pi::agent {

// Context passed to prepareNextTurn. Only valid during the callback.
struct TurnContext {
    const std::vector<AgentMessage>& messages;
};

// Replacement runtime state used by the agent loop before starting another
// provider request. Omitted fields keep the current value.
struct TurnSnapshot {
    std::optional<std::vector<AgentMessage>> context;
    std::optional<ai::Model> model;
};

struct ShouldStopAfterTurnContext {
    const ai::AssistantMessage& message;
    const std::vector<AgentMessage>& toolResults;
    const std::vector<AgentMessage>& context;
    const std::vector<AgentMessage>& newMessages;
};

struct BeforeToolCallContext {
    const ai::AssistantMessage& assistantMessage;
    const ai::ToolCall& toolCall;
    const nlohmann::json& args;
    const std::vector<AgentMessage>& context;
};

struct BeforeToolCallDecision {
    bool block = false;
    std::string reason;
};

struct AfterToolCallContext {
    const ai::AssistantMessage& assistantMessage;
    const ai::ToolCall& toolCall;
    const nlohmann::json& args;
    const AgentToolResult& result;
    bool isError = false;
    const std::vector<AgentMessage>& context;
};

// Field-by-field override of an executed tool result. Omitted fields keep the
// original value; there is no deep merge.
struct AfterToolCallOverride {
    std::optional<std::vector<ai::ContentBlock>> content;
    std::optional<nlohmann::json> details;
    std::optional<bool> isError;
    std::optional<bool> terminate;
};

struct AgentLoopConfig {
    ai::Model model;
    // Either streamFn or provider must be set. streamFn wins when both are set.
    std::shared_ptr<ai::Provider> provider;
    std::function<ai::AssistantMessageEventStream(
        const ai::Model&, const ai::Context&, const ai::StreamOptions&)> streamFn;

    std::vector<std::shared_ptr<AgentTool>> tools;
    std::optional<std::string> systemPrompt;

    // StreamOptions passthrough.
    std::optional<double> temperature;
    std::optional<std::int64_t> maxTokens;
    ai::ProviderHeaders headers;
    std::optional<std::chrono::milliseconds> timeout;
    std::optional<std::size_t> maxRetries;
    std::optional<std::chrono::milliseconds> maxRetryDelay;
    std::optional<std::string> apiKey;

    // AgentMessage[] -> Message[] conversion at the LLM boundary. Defaults to
    // passing user/assistant/toolResult messages through and filtering the
    // rest. Must not throw; if it does, the run fails.
    std::function<std::vector<ai::Message>(const std::vector<AgentMessage>&)> convertToLlm;
    // Applied before convertToLlm. Must not throw.
    std::function<std::vector<AgentMessage>(const std::vector<AgentMessage>&,
                                            const ai::CancellationToken&)> transformContext;
    std::function<std::string(const std::string& provider)> getApiKey;

    std::function<std::vector<AgentMessage>()> getSteeringMessages;
    std::function<std::vector<AgentMessage>()> getFollowUpMessages;
    std::function<bool(const ShouldStopAfterTurnContext&)> shouldStopAfterTurn;
    std::function<std::optional<TurnSnapshot>(const TurnContext&)> prepareNextTurn;

    ToolExecutionMode toolExecution = ToolExecutionMode::Parallel;
    std::function<std::optional<BeforeToolCallDecision>(
        const BeforeToolCallContext&, const ai::CancellationToken&)> beforeToolCall;
    std::function<std::optional<AfterToolCallOverride>(
        const AfterToolCallContext&, const ai::CancellationToken&)> afterToolCall;
    ai::InferenceOptions inference;
};

struct AgentOptions {
    std::vector<AgentMessage> initialMessages;
    QueueMode steeringMode = QueueMode::OneAtATime;
    QueueMode followUpMode = QueueMode::OneAtATime;
};

// Thread-safe snapshot of Agent state.
struct AgentState {
    std::optional<std::string> systemPrompt;
    ai::Model model;
    std::vector<std::shared_ptr<AgentTool>> tools;
    std::vector<AgentMessage> messages;
    std::optional<AgentMessage> streamingMessage;
    std::set<std::string> pendingToolCalls;
    bool isStreaming = false;
    std::optional<std::string> errorMessage;
    QueueMode steeringMode = QueueMode::OneAtATime;
    QueueMode followUpMode = QueueMode::OneAtATime;
};

// Stateful wrapper around the agent loop.
//
// One run executes at a time. Events are delivered synchronously, in
// subscription order, on the run thread. steer()/followUp()/abort() may be
// called from any thread; waitForIdle() must not be called from a listener.
class Agent {
public:
    using Listener = std::function<void(const AgentEvent&)>;
    using SubscriptionId = std::uint64_t;

    explicit Agent(AgentLoopConfig config, AgentOptions options = {});
    // Destruction requests cancellation and joins the run. If a listener
    // releases the last owner, further callbacks stop and the worker keeps
    // its internal state alive until the outstanding future settles.
    ~Agent();

    Agent(const Agent&) = delete;
    Agent& operator=(const Agent&) = delete;
    Agent(Agent&&) = delete;
    Agent& operator=(Agent&&) = delete;

    // Start a run with a new prompt message. Throws std::logic_error when a
    // run is already active. The returned future becomes ready after the run
    // and all listeners have settled.
    std::future<void> prompt(ai::UserContent content);
    std::future<void> prompt(std::string text);
    std::future<void> prompt(const char* text) { return prompt(std::string(text)); }

    // Continue from the current transcript. When the last message is an
    // assistant message, queued steering messages (then queued follow-up
    // messages) are used as the next prompt; with no queued messages this
    // throws std::logic_error, matching pi. "continue" is a C++ keyword, so the
    // method is named continueRun().
    std::future<void> continueRun();

    // Between runs, replace model, provider/streamFn, credentials, headers,
    // temperature, maxTokens and inference options. Preserve history, queues, tools, listeners,
    // system prompt, callbacks and retry/timeout policy. A configured key
    // resolver is checked before the optional synchronous commit (e.g. a
    // session append). Failure leaves the old binding in place. The callback
    // runs without the state lock. New runs and nested switches are rejected.
    void switchModel(AgentLoopConfig target,
                     const std::function<void(const ai::Model&)>& beforeCommit = {});

    // Queue a message to be injected at the next steering drain point.
    void steer(AgentMessage message);
    // Queue a message to be processed after the agent would otherwise stop.
    void followUp(AgentMessage message);

    // Abort the active run, if any. Safe from any thread.
    void abort();

    // Clear transcript, runtime state and both queues. Does not abort an
    // active run (matching pi).
    void reset();

    // Block until the active run and all listener callbacks have finished.
    // Throws std::logic_error when called from the run thread.
    void waitForIdle();

    SubscriptionId subscribe(Listener listener);
    void unsubscribe(SubscriptionId id);

    AgentState state() const;
    bool isStreaming() const;

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

} // namespace pi::agent
