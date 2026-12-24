#include <pi/agent/agent.hpp>

#include "../../support/agent_test_support.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace {

namespace agent = pi::agent;
namespace ai = pi::ai;
using nlohmann::json;
using pi::test_support::FakeTool;
using pi::test_support::assistantMessage;
using pi::test_support::errorResponse;
using pi::test_support::textContent;
using pi::test_support::textResponse;
using pi::test_support::toolCall;
using pi::test_support::toolCallResponse;
using pi::test_support::userMessage;

json normalizeContent(const ai::ContentBlock& block) {
    json result;
    std::visit(
        [&result](const auto& value) {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<T, ai::TextContent>) {
                result = json{{"type", "text"}, {"text", value.text}};
            } else if constexpr (std::is_same_v<T, ai::ThinkingContent>) {
                result = json{{"type", "thinking"}, {"thinking", value.thinking}};
                if (value.thinkingSignature) result["thinkingSignature"] = *value.thinkingSignature;
                if (value.redacted) result["redacted"] = true;
            } else if constexpr (std::is_same_v<T, ai::ToolCall>) {
                result = json{
                    {"type", "toolCall"},
                    {"id", value.id},
                    {"name", value.name},
                    {"arguments", value.arguments},
                };
                if (value.thoughtSignature) result["thoughtSignature"] = *value.thoughtSignature;
            } else if constexpr (std::is_same_v<T, ai::ImageContent>) {
                result = json{
                    {"type", "image"},
                    {"data", value.data},
                    {"mimeType", value.mimeType},
                };
            } else {
                result = json{{"type", "unknown"}};
            }
        },
        block);
    return result;
}

json normalizeUserContent(const ai::UserContent& content) {
    if (const auto* text = std::get_if<std::string>(&content)) {
        return json::array({json{{"type", "text"}, {"text", *text}}});
    }
    json blocks = json::array();
    for (const auto& block : std::get<std::vector<ai::ContentBlock>>(content)) {
        blocks.push_back(normalizeContent(block));
    }
    return blocks;
}

json normalizeContentList(const std::vector<ai::ContentBlock>& content) {
    json blocks = json::array();
    for (const auto& block : content) blocks.push_back(normalizeContent(block));
    return blocks;
}

json normalizeUsage(const ai::Usage& usage) {
    return json{
        {"input", usage.input},
        {"output", usage.output},
        {"cacheRead", usage.cacheRead},
        {"cacheWrite", usage.cacheWrite},
        {"totalTokens", usage.totalTokens},
    };
}

json normalizeAgentMessage(const agent::AgentMessage& message) {
    return std::visit(
        [](const auto& value) -> json {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<T, ai::UserMessage>) {
                return json{{"role", "user"}, {"content", normalizeUserContent(value.content)}};
            } else if constexpr (std::is_same_v<T, ai::AssistantMessage>) {
                json result{
                    {"role", "assistant"},
                    {"api", value.api},
                    {"provider", value.provider},
                    {"model", value.model},
                    {"content", normalizeContentList(value.content)},
                    {"usage", normalizeUsage(value.usage)},
                    {"stopReason", value.stopReason},
                };
                if (value.errorMessage) result["errorMessage"] = *value.errorMessage;
                return result;
            } else if constexpr (std::is_same_v<T, ai::ToolResultMessage>) {
                return json{
                    {"role", "toolResult"},
                    {"toolCallId", value.toolCallId},
                    {"toolName", value.toolName},
                    {"content", normalizeContentList(value.content)},
                    {"details", value.details},
                    {"isError", value.isError},
                };
            } else if constexpr (std::is_same_v<T, agent::BashExecutionMessage>) {
                return json{
                    {"role", "bashExecution"},
                    {"command", value.command},
                    {"output", value.output},
                    {"exitCode", value.exitCode},
                    {"cancelled", value.cancelled},
                    {"truncated", value.truncated},
                    {"details", json::object()},
                };
            } else if constexpr (std::is_same_v<T, agent::CustomMessage>) {
                return json{
                    {"role", "custom"},
                    {"customType", value.customType},
                    {"content", normalizeUserContent(value.content)},
                    {"details", value.details},
                    {"display", value.display},
                };
            } else if constexpr (std::is_same_v<T, agent::BranchSummaryMessage>) {
                return json{{"role", "branchSummary"}, {"summary", value.summary}};
            } else if constexpr (std::is_same_v<T, agent::CompactionSummaryMessage>) {
                return json{{"role", "compactionSummary"}, {"summary", value.summary}};
            } else {
                return json{{"role", "unknown"}};
            }
        },
        message);
}

json normalizeLlmMessage(const ai::Message& message) {
    return std::visit(
        [](const auto& value) { return normalizeAgentMessage(agent::AgentMessage{value}); },
        message);
}

json normalizeToolResult(const agent::AgentToolResult& result) {
    json normalized{
        {"content", normalizeContentList(result.content)},
        {"details", result.details},
    };
    if (result.terminate) normalized["terminate"] = true;
    return normalized;
}

json normalizeAssistantEvent(const ai::AssistantMessageEvent& event) {
    return std::visit(
        [](const auto& value) -> json {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<T, ai::EvStart>) {
                return json{{"type", "start"}, {"partial", normalizeAgentMessage(value.partial)}};
            } else if constexpr (std::is_same_v<T, ai::EvTextStart>) {
                return json{{"type", "text_start"},
                            {"contentIndex", value.contentIndex},
                            {"partial", normalizeAgentMessage(value.partial)}};
            } else if constexpr (std::is_same_v<T, ai::EvTextDelta>) {
                return json{{"type", "text_delta"},
                            {"contentIndex", value.contentIndex},
                            {"delta", value.delta},
                            {"partial", normalizeAgentMessage(value.partial)}};
            } else if constexpr (std::is_same_v<T, ai::EvTextEnd>) {
                return json{{"type", "text_end"},
                            {"contentIndex", value.contentIndex},
                            {"content", value.content},
                            {"partial", normalizeAgentMessage(value.partial)}};
            } else if constexpr (std::is_same_v<T, ai::EvThinkingStart>) {
                return json{{"type", "thinking_start"},
                            {"contentIndex", value.contentIndex},
                            {"partial", normalizeAgentMessage(value.partial)}};
            } else if constexpr (std::is_same_v<T, ai::EvThinkingDelta>) {
                return json{{"type", "thinking_delta"},
                            {"contentIndex", value.contentIndex},
                            {"delta", value.delta},
                            {"partial", normalizeAgentMessage(value.partial)}};
            } else if constexpr (std::is_same_v<T, ai::EvThinkingEnd>) {
                return json{{"type", "thinking_end"},
                            {"contentIndex", value.contentIndex},
                            {"content", value.content},
                            {"partial", normalizeAgentMessage(value.partial)}};
            } else if constexpr (std::is_same_v<T, ai::EvToolCallStart>) {
                return json{{"type", "toolcall_start"},
                            {"contentIndex", value.contentIndex},
                            {"partial", normalizeAgentMessage(value.partial)}};
            } else if constexpr (std::is_same_v<T, ai::EvToolCallDelta>) {
                return json{{"type", "toolcall_delta"},
                            {"contentIndex", value.contentIndex},
                            {"delta", value.delta},
                            {"partial", normalizeAgentMessage(value.partial)}};
            } else if constexpr (std::is_same_v<T, ai::EvToolCallEnd>) {
                return json{{"type", "toolcall_end"},
                            {"contentIndex", value.contentIndex},
                            {"toolCall", normalizeContent(value.toolCall)},
                            {"partial", normalizeAgentMessage(value.partial)}};
            } else {
                return json{{"type", "unknown"}};
            }
        },
        event);
}

json normalizeAgentEvent(const agent::AgentEvent& event) {
    return std::visit(
        [](const auto& value) -> json {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<T, agent::EvAgentStart>) {
                return json{{"kind", "agent_event"}, {"type", "agent_start"}};
            } else if constexpr (std::is_same_v<T, agent::EvTurnStart>) {
                return json{{"kind", "agent_event"}, {"type", "turn_start"}};
            } else if constexpr (std::is_same_v<T, agent::EvAgentEnd>) {
                json messages = json::array();
                for (const auto& message : value.messages) {
                    messages.push_back(normalizeAgentMessage(message));
                }
                return json{{"kind", "agent_event"}, {"type", "agent_end"}, {"messages", messages}};
            } else if constexpr (std::is_same_v<T, agent::EvTurnEnd>) {
                json toolResults = json::array();
                for (const auto& message : value.toolResults) {
                    toolResults.push_back(normalizeAgentMessage(message));
                }
                return json{{"kind", "agent_event"},
                            {"type", "turn_end"},
                            {"message", normalizeAgentMessage(value.message)},
                            {"toolResults", toolResults}};
            } else if constexpr (std::is_same_v<T, agent::EvMessageStart>) {
                return json{{"kind", "agent_event"},
                            {"type", "message_start"},
                            {"message", normalizeAgentMessage(value.message)}};
            } else if constexpr (std::is_same_v<T, agent::EvMessageUpdate>) {
                return json{{"kind", "agent_event"},
                            {"type", "message_update"},
                            {"message", normalizeAgentMessage(value.message)},
                            {"assistantMessageEvent", normalizeAssistantEvent(value.assistantMessageEvent)}};
            } else if constexpr (std::is_same_v<T, agent::EvMessageEnd>) {
                return json{{"kind", "agent_event"},
                            {"type", "message_end"},
                            {"message", normalizeAgentMessage(value.message)}};
            } else if constexpr (std::is_same_v<T, agent::EvToolExecutionStart>) {
                return json{{"kind", "agent_event"},
                            {"type", "tool_execution_start"},
                            {"toolCallId", value.toolCallId},
                            {"toolName", value.toolName},
                            {"args", value.args}};
            } else if constexpr (std::is_same_v<T, agent::EvToolExecutionUpdate>) {
                return json{{"kind", "agent_event"},
                            {"type", "tool_execution_update"},
                            {"toolCallId", value.toolCallId},
                            {"toolName", value.toolName},
                            {"args", value.args},
                            {"partialResult", normalizeToolResult(value.partialResult)}};
            } else {
                return json{{"kind", "agent_event"},
                            {"type", "tool_execution_end"},
                            {"toolCallId", value.toolCallId},
                            {"toolName", value.toolName},
                            {"result", normalizeToolResult(value.result)},
                            {"isError", value.isError}};
            }
        },
        event);
}

agent::AgentMessage parseInitialMessage(const json& source, const ai::Model& model) {
    const std::string role = source.value("role", "");
    if (role == "user") {
        ai::UserMessage message;
        message.content = source.at("content").get<ai::UserContent>();
        message.timestamp = source.value("timestamp", 1);
        return message;
    }
    if (role == "assistant") {
        ai::AssistantMessage message;
        message.content = source.contains("content")
                              ? source.at("content").get<std::vector<ai::ContentBlock>>()
                              : std::vector<ai::ContentBlock>{};
        message.api = model.api;
        message.provider = model.provider;
        message.model = model.id;
        message.usage = ai::Usage{};
        message.stopReason = source.contains("stopReason")
                                 ? source.at("stopReason").get<ai::StopReason>()
                                 : ai::StopReason::Stop;
        message.timestamp = source.value("timestamp", 1);
        return message;
    }
    throw std::runtime_error("unsupported initial message role: " + role);
}

class ScenarioRunner {
public:
    ScenarioRunner(const json& document, const json& scenario)
        : model_(parseModel(document.at("model"))), scenario_(scenario) {
        buildTools();
        buildStreamFn();
    }

    int run() {
        agent::AgentLoopConfig config;
        config.model = model_;
        config.tools = tools_;
        config.streamFn = streamFn_;
        if (scenario_.contains("blockTools")) {
            const json blocked = scenario_.at("blockTools");
            config.beforeToolCall = [blocked](const agent::BeforeToolCallContext& context,
                                              const ai::CancellationToken&) {
                if (!blocked.contains(context.toolCall.name)) return std::optional<agent::BeforeToolCallDecision>{};
                agent::BeforeToolCallDecision decision;
                decision.block = true;
                decision.reason = blocked.at(context.toolCall.name).get<std::string>();
                return std::optional<agent::BeforeToolCallDecision>(decision);
            };
        }
        if (scenario_.contains("afterToolCall")) {
            const json overrideSpec = scenario_.at("afterToolCall");
            config.afterToolCall = [overrideSpec](const agent::AfterToolCallContext& context,
                                                  const ai::CancellationToken&) {
                if (context.toolCall.name != overrideSpec.value("tool", "")) {
                    return std::optional<agent::AfterToolCallOverride>{};
                }
                agent::AfterToolCallOverride override;
                if (overrideSpec.contains("contentText")) {
                    ai::TextContent text;
                    text.text = overrideSpec.at("contentText").get<std::string>();
                    override.content = std::vector<ai::ContentBlock>{ai::ContentBlock{text}};
                }
                if (overrideSpec.contains("isError")) {
                    override.isError = overrideSpec.at("isError").get<bool>();
                }
                if (overrideSpec.contains("terminate")) {
                    override.terminate = overrideSpec.at("terminate").get<bool>();
                }
                return std::optional<agent::AfterToolCallOverride>(override);
            };
        }
        if (scenario_.contains("stopAfterTurn")) {
            auto remaining = std::make_shared<int>(scenario_.at("stopAfterTurn").get<int>());
            config.shouldStopAfterTurn = [remaining](const agent::ShouldStopAfterTurnContext&) {
                if (*remaining <= 0) return true;
                --*remaining;
                return false;
            };
        }
        if (scenario_.contains("toolExecution")) {
            config.toolExecution = scenario_.at("toolExecution").get<std::string>() == "sequential"
                                       ? agent::ToolExecutionMode::Sequential
                                       : agent::ToolExecutionMode::Parallel;
        }

        agent::AgentOptions options;
        options.steeringMode = scenario_.value("queueMode", std::string("one-at-a-time")) == "all"
                                   ? agent::QueueMode::All
                                   : agent::QueueMode::OneAtATime;
        options.followUpMode = scenario_.value("followUpMode", std::string("one-at-a-time")) == "all"
                                   ? agent::QueueMode::All
                                   : agent::QueueMode::OneAtATime;
        if (scenario_.contains("initialMessages")) {
            for (const auto& source : scenario_.at("initialMessages")) {
                options.initialMessages.push_back(parseInitialMessage(source, model_));
            }
        }

        agent_ = std::make_unique<agent::Agent>(config, options);

        const bool abortAfterAssistantStart = scenario_.value("abortAfterAssistantStart", false);
        agent_->subscribe([this, abortAfterAssistantStart](const agent::AgentEvent& event) {
            trace_.push_back(normalizeAgentEvent(event));
            if (abortAfterAssistantStart &&
                std::holds_alternative<agent::EvMessageStart>(event)) {
                const auto& start = std::get<agent::EvMessageStart>(event);
                if (std::holds_alternative<ai::AssistantMessage>(start.message) && !aborted_) {
                    aborted_ = true;
                    agent_->abort();
                }
            }
        });

        for (const auto& text : scenario_.value("steering", json::array())) {
            agent_->steer(userMessage(text.get<std::string>(), 1));
        }
        for (const auto& text : scenario_.value("followUps", json::array())) {
            agent_->followUp(userMessage(text.get<std::string>(), 1));
        }

        if (scenario_.value("continue", false)) {
            agent_->continueRun().get();
        } else {
            agent_->prompt(scenario_.value("prompt", std::string{}))
                .get();
        }
        agent_->waitForIdle();

        const auto state = agent_->state();
        json messages = json::array();
        for (const auto& message : state.messages) messages.push_back(normalizeAgentMessage(message));
        trace_.push_back(json{{"kind", "state"},
                              {"isStreaming", state.isStreaming},
                              {"errorMessage", state.errorMessage ? json(*state.errorMessage) : json(nullptr)},
                              {"messages", messages}});

        for (const auto& line : trace_) {
            std::cout << line.dump() << "\n";
        }
        return 0;
    }

private:
    static ai::Model parseModel(const json& source) {
        ai::Model model;
        model.id = source.value("id", "");
        model.name = source.value("name", "");
        model.api = source.value("api", "");
        model.provider = source.value("provider", "");
        model.baseUrl = source.value("baseUrl", "");
        model.reasoning = source.value("reasoning", false);
        model.contextWindow = source.value("contextWindow", 0);
        model.maxTokens = source.value("maxTokens", 0);
        model.input.clear();
        for (const auto& input : source.value("input", json::array())) {
            model.input.push_back(input.get<std::string>() == "image" ? ai::ModelInput::Image
                                                                      : ai::ModelInput::Text);
        }
        return model;
    }

    void buildTools() {
        for (const auto& spec : scenario_.value("tools", json::array())) {
            const json toolSpec = spec;
            auto handler = [toolSpec](const agent::AgentToolCallContext&,
                                      const ai::CancellationToken&,
                                      const agent::AgentToolUpdateCallback& onUpdate) -> agent::AgentToolResult {
                if (toolSpec.contains("throw")) {
                    throw std::runtime_error(toolSpec.at("throw").get<std::string>());
                }
                for (const auto& update : toolSpec.value("updates", json::array())) {
                    agent::AgentToolResult partial;
                    partial.content = {ai::ContentBlock{textContent(update.get<std::string>())}};
                    partial.details = json::object();
                    onUpdate(partial);
                }
                agent::AgentToolResult result;
                if (toolSpec.contains("result")) {
                    const auto& specResult = toolSpec.at("result");
                    if (specResult.contains("content")) {
                        result.content = specResult.at("content").get<std::vector<ai::ContentBlock>>();
                    }
                    if (specResult.contains("details")) {
                        result.details = specResult.at("details");
                    }
                    result.terminate = specResult.value("terminate", false);
                }
                return result;
            };

            const agent::ToolExecutionMode mode =
                spec.value("executionMode", std::string("parallel")) == "sequential"
                    ? agent::ToolExecutionMode::Sequential
                    : agent::ToolExecutionMode::Parallel;

            tools_.push_back(std::make_shared<FakeTool>(spec.value("name", std::string{}),
                                                        handler,
                                                        spec.value("parameters", json{{"type", "object"}}),
                                                        mode,
                                                        spec.value("label", std::string{}),
                                                        spec.value("description", std::string{})));
        }
    }

    void buildStreamFn() {
        streamFn_ = [this](const ai::Model& model, const ai::Context& context, const ai::StreamOptions& options) {
            ++callCount_;
            json messages = json::array();
            for (const auto& message : context.messages) {
                messages.push_back(normalizeLlmMessage(message));
            }
            json tools = json::array();
            for (const auto& tool : context.tools) {
                tools.push_back(json{
                    {"name", tool.name},
                    {"description", tool.description},
                    {"parameters", tool.parameters},
                });
            }
            trace_.push_back(json{{"kind", "llm_request"},
                                  {"call", callCount_},
                                  {"model", model.id},
                                  {"systemPrompt", context.systemPrompt ? *context.systemPrompt : ""},
                                  {"messages", messages},
                                  {"tools", tools}});

            const auto responses = scenario_.value("responses", json::array());
            if (callCount_ <= static_cast<int>(responses.size())) {
                return makeStream(responses[callCount_ - 1], model, options);
            }
            return makeErrorStream(model, "no scripted response");
        };
    }

    ai::AssistantMessageEventStream makeErrorStream(const ai::Model& model,
                                                    const std::string& message) {
        auto stream = ai::createAssistantMessageEventStream();
        ai::EvStart start;
        start.partial = assistantMessage(model, {});
        stream.push(start);
        ai::EvError error;
        error.reason = ai::StopReason::Error;
        error.error = assistantMessage(model, {}, ai::StopReason::Error, message);
        stream.push(error);
        return stream;
    }

    ai::AssistantMessageEventStream makeStream(const json& response,
                                               const ai::Model& model,
                                               const ai::StreamOptions& options) {
        if (response.contains("error")) {
            return makeErrorStream(model, response.at("error").value("message", "error"));
        }

        if (response.value("waitForAbort", false)) {
            auto stream = ai::createAssistantMessageEventStream();
            ai::EvStart start;
            start.partial = assistantMessage(model, {});
            stream.push(start);

            const std::shared_ptr<ai::CancellationToken> token = options.cancellation;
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

        if (response.contains("toolCalls") && !response.at("toolCalls").empty()) {
            std::vector<ai::ToolCall> calls;
            for (const auto& call : response.at("toolCalls")) {
                ai::ToolCall parsed;
                parsed.id = call.value("id", "");
                parsed.name = call.value("name", "");
                parsed.arguments = call.value("arguments", json::object());
                calls.push_back(parsed);
            }
            auto events = toolCallResponse(model, calls);
            auto stream = ai::createAssistantMessageEventStream();
            for (const auto& event : events) stream.push(event);
            return stream;
        }

        auto events = textResponse(model, response.value("text", std::string{}));
        auto stream = ai::createAssistantMessageEventStream();
        for (const auto& event : events) stream.push(event);
        return stream;
    }

    ai::Model model_;
    json scenario_;
    std::vector<std::shared_ptr<agent::AgentTool>> tools_;
    std::function<ai::AssistantMessageEventStream(const ai::Model&,
                                                 const ai::Context&,
                                                 const ai::StreamOptions&)>
        streamFn_;
    std::unique_ptr<agent::Agent> agent_;
    std::vector<json> trace_;
    int callCount_ = 0;
    bool aborted_ = false;
};

} // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        std::cerr << "usage: pi_agent_reference_trace <scenario-file> <scenario-name>\n";
        return 2;
    }

    std::ifstream input(argv[1]);
    if (!input) {
        std::cerr << "cannot open scenario file: " << argv[1] << "\n";
        return 1;
    }

    json document;
    input >> document;
    const std::string scenarioName = argv[2];
    if (!document.at("scenarios").contains(scenarioName)) {
        std::cerr << "unknown scenario: " << scenarioName << "\n";
        return 1;
    }

    try {
        ScenarioRunner runner(document, document.at("scenarios").at(scenarioName));
        return runner.run();
    } catch (const std::exception& error) {
        std::cerr << "agent trace failed: " << error.what() << "\n";
        return 1;
    }
}
