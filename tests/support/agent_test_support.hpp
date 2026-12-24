#pragma once

#include <pi/agent/agent.hpp>
#include <pi/agent/tool.hpp>

#include <pi/ai/event_stream.hpp>
#include <pi/ai/events.hpp>
#include <pi/ai/message.hpp>
#include <pi/ai/provider.hpp>

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace pi::test_support {

using agent::AgentTool;
using agent::AgentToolCallContext;
using agent::AgentToolResult;
using agent::AgentToolUpdateCallback;
using agent::ToolExecutionMode;

inline ai::Model testModel() {
    ai::Model model;
    model.id = "test-model";
    model.name = "Test Model";
    model.api = "openai-completions";
    model.provider = "test";
    model.baseUrl = "http://127.0.0.1:1";
    model.input = {ai::ModelInput::Text};
    model.contextWindow = 128000;
    model.maxTokens = 4096;
    return model;
}

inline ai::TextContent textContent(std::string value) {
    ai::TextContent content;
    content.text = std::move(value);
    return content;
}

inline ai::UserMessage userMessage(std::string text, std::int64_t timestamp = 1) {
    ai::UserMessage message;
    message.content = std::vector<ai::ContentBlock>{ai::ContentBlock{textContent(std::move(text))}};
    message.timestamp = timestamp;
    return message;
}

inline ai::ToolCall toolCall(std::string id, std::string name, nlohmann::json arguments) {
    ai::ToolCall call;
    call.id = std::move(id);
    call.name = std::move(name);
    call.arguments = std::move(arguments);
    return call;
}

inline ai::AssistantMessage assistantMessage(const ai::Model& model,
                                            std::vector<ai::ContentBlock> content,
                                            ai::StopReason stopReason = ai::StopReason::Stop,
                                            std::string errorMessage = {}) {
    ai::AssistantMessage message;
    message.content = std::move(content);
    message.api = model.api;
    message.provider = model.provider;
    message.model = model.id;
    message.stopReason = stopReason;
    if (!errorMessage.empty()) message.errorMessage = std::move(errorMessage);
    message.timestamp = 1;
    return message;
}

inline std::vector<ai::AssistantMessageEvent> textResponse(const ai::Model& model,
                                                           const std::string& text,
                                                           ai::StopReason stopReason = ai::StopReason::Stop) {
    ai::AssistantMessage start = assistantMessage(model, {});
    ai::AssistantMessage partial = assistantMessage(model, {textContent(text)}, stopReason);

    ai::EvStart startEvent;
    startEvent.partial = start;

    ai::EvTextStart textStart;
    textStart.contentIndex = 0;
    textStart.partial = partial;

    ai::EvTextDelta textDelta;
    textDelta.contentIndex = 0;
    textDelta.delta = text;
    textDelta.partial = partial;

    ai::EvTextEnd textEnd;
    textEnd.contentIndex = 0;
    textEnd.content = text;
    textEnd.partial = partial;

    ai::EvDone done;
    done.reason = stopReason;
    done.message = partial;

    return {startEvent, textStart, textDelta, textEnd, done};
}

inline std::vector<ai::AssistantMessageEvent> toolCallResponse(const ai::Model& model,
                                                               const std::vector<ai::ToolCall>& calls,
                                                               const std::string& text = "") {
    std::vector<ai::ContentBlock> content;
    if (!text.empty()) content.push_back(textContent(text));
    for (const auto& call : calls) content.push_back(call);

    ai::AssistantMessage start = assistantMessage(model, {});
    ai::AssistantMessage partial = assistantMessage(model, content, ai::StopReason::ToolUse);

    ai::EvStart startEvent;
    startEvent.partial = start;

    std::vector<ai::AssistantMessageEvent> events{startEvent};
    for (std::size_t index = 0; index < calls.size(); ++index) {
        ai::EvToolCallStart callStart;
        callStart.contentIndex = index + (text.empty() ? 0 : 1);
        callStart.partial = partial;
        events.push_back(callStart);

        ai::EvToolCallEnd callEnd;
        callEnd.contentIndex = callStart.contentIndex;
        callEnd.toolCall = calls[index];
        callEnd.partial = partial;
        events.push_back(callEnd);
    }

    ai::EvDone done;
    done.reason = ai::StopReason::ToolUse;
    done.message = partial;
    events.push_back(done);
    return events;
}

inline std::vector<ai::AssistantMessageEvent> errorResponse(const ai::Model& model,
                                                            ai::StopReason reason,
                                                            const std::string& message) {
    ai::EvStart startEvent;
    startEvent.partial = assistantMessage(model, {});

    ai::EvError error;
    error.reason = reason;
    error.error = assistantMessage(model, {}, reason, message);

    return {startEvent, error};
}

class ScriptedProvider final : public ai::Provider {
public:
    explicit ScriptedProvider(std::vector<std::vector<ai::AssistantMessageEvent>> responses)
        : responses_(std::move(responses)) {}

    ai::AssistantMessageEventStream stream(const ai::Model& model,
                                           const ai::Context& context,
                                           const ai::StreamOptions& options) override {
        std::vector<ai::AssistantMessageEvent> events;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            ++callCount_;
            models_.push_back(model);
            contexts_.push_back(context);
            options_.push_back(options);
            if (nextResponse_ < responses_.size()) {
                events = responses_[nextResponse_++];
            }
        }

        auto stream = ai::createAssistantMessageEventStream();
        if (events.empty()) {
            ai::EvError error;
            error.reason = ai::StopReason::Error;
            error.error = assistantMessage(model, {}, ai::StopReason::Error, "no scripted response");
            stream.push(error);
        } else {
            for (const auto& event : events) stream.push(event);
        }
        return stream;
    }

    std::size_t callCount() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return callCount_;
    }

    std::vector<ai::Context> contexts() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return contexts_;
    }

    std::vector<ai::StreamOptions> options() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return options_;
    }

private:
    std::vector<std::vector<ai::AssistantMessageEvent>> responses_;
    mutable std::mutex mutex_;
    std::size_t nextResponse_ = 0;
    std::size_t callCount_ = 0;
    std::vector<ai::Model> models_;
    std::vector<ai::Context> contexts_;
    std::vector<ai::StreamOptions> options_;
};

// Pushes a start event, waits for cancellation, then terminates with an
// aborted error. Used to test abort during streaming deterministically.
class AbortAwareProvider final : public ai::Provider {
public:
    ai::AssistantMessageEventStream stream(const ai::Model& model,
                                           const ai::Context&,
                                           const ai::StreamOptions& options) override {
        auto stream = ai::createAssistantMessageEventStream();

        ai::EvStart startEvent;
        startEvent.partial = assistantMessage(model, {});
        stream.push(startEvent);

        std::shared_ptr<ai::CancellationToken> token = options.cancellation;
        std::thread producer([stream, token, model]() mutable {
            if (token) token->wait_for(std::chrono::seconds(5));
            const bool aborted = token && token->requested();
            ai::EvError error;
            error.reason = aborted ? ai::StopReason::Aborted : ai::StopReason::Error;
            error.error = assistantMessage(model,
                                          {},
                                          error.reason,
                                          aborted ? "aborted" : "not aborted");
            stream.push(error);
        });
        producer.detach();
        return stream;
    }
};

class FakeTool final : public AgentTool {
public:
    using Handler = std::function<AgentToolResult(
        const AgentToolCallContext&, const ai::CancellationToken&, const AgentToolUpdateCallback&)>;

    FakeTool(std::string name,
             Handler handler,
             nlohmann::json parameters = nlohmann::json{{"type", "object"}},
             ToolExecutionMode mode = ToolExecutionMode::Parallel,
             std::string label = "Fake",
             std::string description = "Fake tool")
        : name_(std::move(name)),
          label_(std::move(label)),
          description_(std::move(description)),
          parameters_(std::move(parameters)),
          mode_(mode),
          handler_(std::move(handler)) {}

    std::string name() const override { return name_; }
    std::string label() const override { return label_; }
    std::string description() const override { return description_; }
    nlohmann::json parameters() const override { return parameters_; }
    ToolExecutionMode executionMode() const override { return mode_; }

    AgentToolResult execute(const AgentToolCallContext& context,
                            const ai::CancellationToken& signal,
                            const AgentToolUpdateCallback& onUpdate) override {
        ++executeCount_;
        return handler_(context, signal, onUpdate);
    }

    int executeCount() const { return executeCount_.load(); }

private:
    std::string name_;
    std::string label_;
    std::string description_;
    nlohmann::json parameters_;
    ToolExecutionMode mode_;
    Handler handler_;
    std::atomic<int> executeCount_{0};
};

inline std::string eventName(const agent::AgentEvent& event) {
    return std::visit(
        [](const auto& value) -> std::string {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<T, agent::EvAgentStart>) return "agent_start";
            if constexpr (std::is_same_v<T, agent::EvAgentEnd>) return "agent_end";
            if constexpr (std::is_same_v<T, agent::EvTurnStart>) return "turn_start";
            if constexpr (std::is_same_v<T, agent::EvTurnEnd>) return "turn_end";
            if constexpr (std::is_same_v<T, agent::EvMessageStart>) return "message_start";
            if constexpr (std::is_same_v<T, agent::EvMessageUpdate>) return "message_update";
            if constexpr (std::is_same_v<T, agent::EvMessageEnd>) return "message_end";
            if constexpr (std::is_same_v<T, agent::EvToolExecutionStart>) return "tool_execution_start";
            if constexpr (std::is_same_v<T, agent::EvToolExecutionUpdate>) return "tool_execution_update";
            if constexpr (std::is_same_v<T, agent::EvToolExecutionEnd>) return "tool_execution_end";
            return "unknown";
        },
        event);
}

inline std::vector<std::string> eventNames(const std::vector<agent::AgentEvent>& events) {
    std::vector<std::string> names;
    names.reserve(events.size());
    for (const auto& event : events) names.push_back(eventName(event));
    return names;
}

inline std::size_t countEvents(const std::vector<agent::AgentEvent>& events, const std::string& name) {
    std::size_t count = 0;
    for (const auto& event : events) {
        if (eventName(event) == name) ++count;
    }
    return count;
}

inline AgentToolResult toolResult(std::string text, bool terminate = false) {
    AgentToolResult result;
    result.content = {ai::ContentBlock{textContent(std::move(text))}};
    result.details = nlohmann::json::object();
    result.terminate = terminate;
    return result;
}

} // namespace pi::test_support
