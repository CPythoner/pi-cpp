#include "agent/agent_loop.hpp"

#include "agent/convert_to_llm.hpp"
#include "agent/time.hpp"
#include "agent/tool_validation.hpp"

#include <pi/ai/event_stream.hpp>
#include <pi/ai/events.hpp>
#include <pi/ai/provider.hpp>

#include <atomic>
#include <exception>
#include <future>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace pi::agent::detail {
namespace {

template <class... Ts>
struct Overload : Ts... {
    using Ts::operator()...;
};
template <class... Ts>
Overload(Ts...) -> Overload<Ts...>;

ai::AssistantMessage makeErrorAssistant(const ai::Model& model, const std::string& message) {
    ai::TextContent text;
    text.text = "";

    ai::AssistantMessage assistant;
    assistant.content = {ai::ContentBlock{text}};
    assistant.api = model.api;
    assistant.provider = model.provider;
    assistant.model = model.id;
    assistant.stopReason = ai::StopReason::Error;
    assistant.errorMessage = message;
    assistant.timestamp = nowMillis();
    return assistant;
}

bool isTerminal(const ai::AssistantMessageEvent& event) {
    return std::holds_alternative<ai::EvDone>(event) ||
           std::holds_alternative<ai::EvError>(event);
}

const ai::AssistantMessage& partialOf(const ai::AssistantMessageEvent& event) {
    return std::visit(
        Overload{
            [](const ai::EvStart& value) -> const ai::AssistantMessage& { return value.partial; },
            [](const ai::EvTextStart& value) -> const ai::AssistantMessage& { return value.partial; },
            [](const ai::EvTextDelta& value) -> const ai::AssistantMessage& { return value.partial; },
            [](const ai::EvTextEnd& value) -> const ai::AssistantMessage& { return value.partial; },
            [](const ai::EvThinkingStart& value) -> const ai::AssistantMessage& { return value.partial; },
            [](const ai::EvThinkingDelta& value) -> const ai::AssistantMessage& { return value.partial; },
            [](const ai::EvThinkingEnd& value) -> const ai::AssistantMessage& { return value.partial; },
            [](const ai::EvToolCallStart& value) -> const ai::AssistantMessage& { return value.partial; },
            [](const ai::EvToolCallDelta& value) -> const ai::AssistantMessage& { return value.partial; },
            [](const ai::EvToolCallEnd& value) -> const ai::AssistantMessage& { return value.partial; },
            [](const ai::EvDone& value) -> const ai::AssistantMessage& { return value.message; },
            [](const ai::EvError& value) -> const ai::AssistantMessage& { return value.error; },
        },
        event);
}

ai::AssistantMessage terminalMessage(const ai::AssistantMessageEvent& event) {
    if (const auto* done = std::get_if<ai::EvDone>(&event)) return done->message;
    if (const auto* error = std::get_if<ai::EvError>(&event)) return error->error;
    throw std::logic_error("unexpected non-terminal assistant event");
}

AgentToolResult makeErrorToolResult(const std::string& message) {
    ai::TextContent text;
    text.text = message;

    AgentToolResult result;
    result.content = {ai::ContentBlock{text}};
    result.details = nlohmann::json::object();
    return result;
}

std::vector<ai::ToolCall> collectToolCalls(const ai::AssistantMessage& assistant) {
    std::vector<ai::ToolCall> calls;
    for (const auto& block : assistant.content) {
        if (const auto* call = std::get_if<ai::ToolCall>(&block)) {
            calls.push_back(*call);
        }
    }
    return calls;
}

std::shared_ptr<AgentTool> findTool(const AgentLoopConfig& config, const std::string& name) {
    for (const auto& tool : config.tools) {
        if (tool && tool->name() == name) return tool;
    }
    return nullptr;
}

ai::StreamOptions makeStreamOptions(const LoopHost& host) {
    const auto& config = host.config;
    ai::StreamOptions options;
    options.temperature = config.temperature;
    options.maxTokens = config.maxTokens;
    options.inference = config.inference;
    options.headers = config.headers;
    options.timeout = config.timeout;
    options.maxRetries = config.maxRetries;
    options.maxRetryDelay = config.maxRetryDelay;
    options.cancellation = host.signal;

    std::optional<std::string> resolvedApiKey;
    if (config.getApiKey) {
        const std::string key = config.getApiKey(host.model.provider);
        if (!key.empty()) resolvedApiKey = key;
    }
    if (!resolvedApiKey) resolvedApiKey = config.apiKey;
    options.apiKey = resolvedApiKey;
    return options;
}

ai::AssistantMessage streamAssistantResponse(LoopHost& host, std::vector<AgentMessage>& context) {
    const auto& config = host.config;

    std::vector<AgentMessage> messages = context;
    if (config.transformContext) {
        messages = config.transformContext(context, *host.signal);
    }

    std::vector<ai::Message> llmMessages;
    if (config.convertToLlm) {
        llmMessages = config.convertToLlm(messages);
    } else {
        llmMessages = defaultConvertToLlm(messages);
    }
    llmMessages = repairToolHistory(llmMessages);

    ai::Context llmContext;
    llmContext.systemPrompt = host.systemPrompt;
    llmContext.messages = std::move(llmMessages);
    for (const auto& tool : config.tools) {
        if (!tool) continue;
        llmContext.tools.push_back(ai::ToolDefinition{
            tool->name(),
            tool->description(),
            tool->parameters(),
        });
    }

    const ai::StreamOptions options = makeStreamOptions(host);
    ai::AssistantMessageEventStream stream;
    if (config.streamFn) {
        stream = config.streamFn(host.model, llmContext, options);
    } else {
        stream = config.provider->stream(host.model, llmContext, options);
    }

    bool addedPartial = false;
    while (const auto event = stream.next()) {
        if (std::get_if<ai::EvStart>(&*event) != nullptr) {
            const auto& partial = partialOf(*event);
            context.emplace_back(partial);
            addedPartial = true;
            host.emit(EvMessageStart{AgentMessage{partial}});
            continue;
        }

        if (isTerminal(*event)) {
            const ai::AssistantMessage message = terminalMessage(*event);
            if (addedPartial) {
                context.back() = AgentMessage{message};
            } else {
                context.emplace_back(message);
                host.emit(EvMessageStart{AgentMessage{message}});
            }
            host.emit(EvMessageEnd{AgentMessage{message}});
            return message;
        }

        if (!addedPartial) continue;
        const auto& partial = partialOf(*event);
        context.back() = AgentMessage{partial};
        host.emit(EvMessageUpdate{AgentMessage{partial}, *event});
    }

    // A provider that ends its stream without a terminal event is a protocol
    // error. Synthesize an error message instead of hanging on result().
    ai::AssistantMessage missing =
        makeErrorAssistant(host.model, "Provider stream ended without a terminal event");
    if (addedPartial) {
        context.back() = AgentMessage{missing};
    } else {
        context.emplace_back(missing);
        host.emit(EvMessageStart{AgentMessage{missing}});
    }
    host.emit(EvMessageEnd{AgentMessage{missing}});
    return missing;
}

struct PreparedToolCall {
    ai::ToolCall toolCall;
    std::shared_ptr<AgentTool> tool;
    nlohmann::json args;
};

struct ToolOutcome {
    ai::ToolCall toolCall;
    AgentToolResult result;
    bool isError = false;
};

struct Preparation {
    std::optional<PreparedToolCall> prepared;
    std::optional<ToolOutcome> immediate;
};

Preparation prepareToolCall(LoopHost& host,
                            const ai::AssistantMessage& assistant,
                            const ai::ToolCall& call,
                            const std::vector<AgentMessage>& context) {
    const auto tool = findTool(host.config, call.name);
    if (!tool) {
        return Preparation{std::nullopt, ToolOutcome{call, makeErrorToolResult("Tool " + call.name + " not found"), true}};
    }

    try {
        const nlohmann::json preparedArguments = tool->prepareArguments(call.arguments);
        const auto validation = validateToolArguments(call.name, tool->parameters(), preparedArguments);
        if (!validation.ok) {
            return Preparation{std::nullopt, ToolOutcome{call, makeErrorToolResult(validation.errorMessage), true}};
        }

        if (host.signal->requested()) {
            return Preparation{std::nullopt, ToolOutcome{call, makeErrorToolResult("Operation aborted"), true}};
        }

        if (host.config.beforeToolCall) {
            const auto decision = host.config.beforeToolCall(
                BeforeToolCallContext{assistant, call, validation.value, context}, *host.signal);
            if (host.signal->requested()) {
                return Preparation{std::nullopt, ToolOutcome{call, makeErrorToolResult("Operation aborted"), true}};
            }
            if (decision && decision->block) {
                const std::string reason =
                    decision->reason.empty() ? "Tool execution was blocked" : decision->reason;
                return Preparation{std::nullopt, ToolOutcome{call, makeErrorToolResult(reason), true}};
            }
        }

        if (host.signal->requested()) {
            return Preparation{std::nullopt, ToolOutcome{call, makeErrorToolResult("Operation aborted"), true}};
        }

        PreparedToolCall prepared;
        prepared.toolCall = call;
        prepared.tool = tool;
        prepared.args = validation.value;
        return Preparation{prepared, std::nullopt};
    } catch (const std::exception& error) {
        return Preparation{std::nullopt, ToolOutcome{call, makeErrorToolResult(error.what()), true}};
    } catch (...) {
        return Preparation{std::nullopt, ToolOutcome{call, makeErrorToolResult("Unknown tool preparation error"), true}};
    }
}

ToolOutcome executePreparedToolCall(const PreparedToolCall& prepared,
                                    const ai::CancellationToken& signal,
                                    std::function<void(EvToolExecutionUpdate)> sendUpdate) {
    auto acceptingUpdates = std::make_shared<std::atomic<bool>>(true);
    struct UpdateGuard {
        std::shared_ptr<std::atomic<bool>> flag;
        ~UpdateGuard() { flag->store(false, std::memory_order_release); }
    } guard{acceptingUpdates};

    try {
        AgentToolUpdateCallback onUpdate =
            [sendUpdate = std::move(sendUpdate), call = prepared.toolCall, acceptingUpdates](const AgentToolResult& partialResult) {
                if (!acceptingUpdates->load(std::memory_order_acquire)) return;
                sendUpdate(EvToolExecutionUpdate{
                    call.id,
                    call.name,
                    call.arguments,
                    nlohmann::json(partialResult),
                });
            };

        AgentToolResult result = prepared.tool->execute(
            AgentToolCallContext{prepared.toolCall.id, prepared.toolCall.name, prepared.args},
            signal,
            onUpdate);
        return ToolOutcome{prepared.toolCall, std::move(result), false};
    } catch (const std::exception& error) {
        return ToolOutcome{prepared.toolCall, makeErrorToolResult(error.what()), true};
    } catch (...) {
        return ToolOutcome{prepared.toolCall, makeErrorToolResult("Unknown tool execution error"), true};
    }
}

ToolOutcome finalizeExecutedToolCall(LoopHost& host,
                                     const ai::AssistantMessage& assistant,
                                     const PreparedToolCall& prepared,
                                     ToolOutcome outcome,
                                     const std::vector<AgentMessage>& context) {
    if (!host.config.afterToolCall) return outcome;

    try {
        const auto override = host.config.afterToolCall(
            AfterToolCallContext{
                assistant,
                prepared.toolCall,
                prepared.args,
                outcome.result,
                outcome.isError,
                context,
            },
            *host.signal);
        if (override) {
            if (override->content) outcome.result.content = *override->content;
            if (override->details) outcome.result.details = *override->details;
            if (override->terminate) outcome.result.terminate = *override->terminate;
            if (override->isError) outcome.isError = *override->isError;
        }
    } catch (const std::exception& error) {
        outcome.result = makeErrorToolResult(error.what());
        outcome.isError = true;
    } catch (...) {
        outcome.result = makeErrorToolResult("Unknown afterToolCall error");
        outcome.isError = true;
    }
    return outcome;
}

void emitToolExecutionEnd(LoopHost& host, const ToolOutcome& outcome) {
    host.emit(EvToolExecutionEnd{
        outcome.toolCall.id,
        outcome.toolCall.name,
        nlohmann::json(outcome.result),
        outcome.isError,
    });
}

ai::ToolResultMessage createToolResultMessage(const ToolOutcome& outcome) {
    ai::ToolResultMessage message;
    message.toolCallId = outcome.toolCall.id;
    message.toolName = outcome.toolCall.name;
    message.content = outcome.result.content;
    message.details = outcome.result.details;
    message.isError = outcome.isError;
    message.timestamp = nowMillis();
    return message;
}

void emitToolResultMessage(LoopHost& host, const ai::ToolResultMessage& message) {
    const AgentMessage agentMessage{message};
    host.emit(EvMessageStart{agentMessage});
    host.emit(EvMessageEnd{agentMessage});
}

bool shouldTerminate(const std::vector<ToolOutcome>& outcomes) {
    if (outcomes.empty()) return false;
    for (const auto& outcome : outcomes) {
        if (!outcome.result.terminate) return false;
    }
    return true;
}

struct BatchResult {
    std::vector<AgentMessage> messages;
    bool terminate = false;
};

BatchResult executeToolBatch(LoopHost& host,
                             const ai::AssistantMessage& assistant,
                             const std::vector<ai::ToolCall>& toolCalls,
                             const std::vector<AgentMessage>& context) {
    std::vector<std::optional<ToolOutcome>> outcomes(toolCalls.size());
    std::vector<std::pair<std::size_t, PreparedToolCall>> prepared;

    std::size_t processed = 0;
    for (std::size_t index = 0; index < toolCalls.size(); ++index) {
        const auto& call = toolCalls[index];
        host.emit(EvToolExecutionStart{call.id, call.name, call.arguments});

        const Preparation preparation = prepareToolCall(host, assistant, call, context);
        if (preparation.immediate) {
            emitToolExecutionEnd(host, *preparation.immediate);
            outcomes[index] = *preparation.immediate;
        } else {
            prepared.emplace_back(index, *preparation.prepared);
        }

        processed = index + 1;
        if (host.signal->requested()) break;
    }

    // Only the run thread touches LoopHost or calls listeners. Drain progress
    // while the workers are active, including when a later call finishes first.
    using Completion = std::pair<std::size_t, ToolOutcome>;
    using Progress = std::pair<std::size_t, EvToolExecutionUpdate>;
    using Notice = std::variant<Progress, Completion>;
    ai::EventStream<Notice, bool> notices(
        [](const Notice&) { return false; }, [](const Notice&) { return false; });
    ai::CombinedCancellation batchSignal({host.signal});
    std::vector<std::future<void>> workers;
    workers.reserve(prepared.size());
    try {
        for (std::size_t i = 0; i < prepared.size(); ++i) {
            workers.push_back(std::async(std::launch::async, [&, i, notices]() mutable {
                try {
                    auto outcome = executePreparedToolCall(
                        prepared[i].second, batchSignal.token(),
                        [notices, i](EvToolExecutionUpdate update) mutable {
                            notices.push(Progress{i, std::move(update)});
                        });
                    notices.push(Completion{i, std::move(outcome)});
                } catch (...) {
                    // Wake the consumer even if no completion could be published.
                    notices.end();
                    throw;
                }
            }));
        }

        std::size_t remaining = workers.size();
        while (remaining > 0) {
            auto notice = notices.next();
            if (!notice) {
                batchSignal.token().request();
                break;  // get() below propagates the worker exception.
            }
            if (auto* update = std::get_if<Progress>(&*notice)) {
                // A helper may have entered the callback just before execute returned.
                if (!outcomes[prepared[update->first].first]) host.emit(std::move(update->second));
                continue;
            }
            auto& completion = std::get<Completion>(*notice);
            const auto& entry = prepared[completion.first];
            auto outcome = finalizeExecutedToolCall(
                host, assistant, entry.second, std::move(completion.second), context);
            emitToolExecutionEnd(host, outcome);
            outcomes[entry.first] = std::move(outcome);
            --remaining;
        }
        for (auto& worker : workers) worker.get();
    } catch (...) {
        // Stop sibling tools before futures join. Keep listener errors distinct
        // from a user-requested abort of the enclosing run.
        notices.end();
        batchSignal.token().request();
        throw;
    }

    BatchResult batch;
    std::vector<ToolOutcome> finalized;
    for (std::size_t index = 0; index < processed; ++index) {
        if (!outcomes[index]) continue;
        const auto toolResultMessage = createToolResultMessage(*outcomes[index]);
        emitToolResultMessage(host, toolResultMessage);
        batch.messages.emplace_back(toolResultMessage);
        finalized.push_back(*outcomes[index]);
    }
    batch.terminate = shouldTerminate(finalized);
    return batch;
}

BatchResult executeToolCalls(LoopHost& host,
                             const ai::AssistantMessage& assistant,
                             const std::vector<ai::ToolCall>& toolCalls,
                             const std::vector<AgentMessage>& context) {
    bool hasSequentialToolCall = false;
    for (const auto& call : toolCalls) {
        const auto tool = findTool(host.config, call.name);
        if (tool && tool->executionMode() == ToolExecutionMode::Sequential) {
            hasSequentialToolCall = true;
            break;
        }
    }

    if (host.config.toolExecution != ToolExecutionMode::Sequential && !hasSequentialToolCall) {
        return executeToolBatch(host, assistant, toolCalls, context);
    }

    // Each one-call batch must publish its result before the next start.
    // Use the same run-thread dispatch even when a serial tool reports
    // progress from a helper thread or waits for listener cancellation.
    BatchResult batch;
    batch.terminate = !toolCalls.empty();
    for (const auto& call : toolCalls) {
        auto single = executeToolBatch(host, assistant, {call}, context);
        batch.terminate = batch.terminate && single.terminate;
        batch.messages.push_back(std::move(single.messages.front()));
        if (host.signal->requested()) break;
    }
    return batch;
}

void runLoop(LoopHost& host, std::vector<AgentMessage>& context, bool skipInitialSteeringPoll) {
    bool firstTurn = true;
    std::vector<AgentMessage> pending;
    if (!skipInitialSteeringPoll) {
        pending = host.pollSteering();
    }

    while (true) {
        bool hasMoreToolCalls = true;

        while (hasMoreToolCalls || !pending.empty()) {
            if (!firstTurn) {
                host.emit(EvTurnStart{});
            } else {
                firstTurn = false;
            }

            if (!pending.empty()) {
                for (const auto& message : pending) {
                    host.emit(EvMessageStart{message});
                    host.emit(EvMessageEnd{message});
                    context.push_back(message);
                    host.newMessages.push_back(message);
                }
                pending.clear();
            }

            const ai::AssistantMessage assistant = streamAssistantResponse(host, context);
            host.newMessages.emplace_back(assistant);

            if (assistant.stopReason == ai::StopReason::Error ||
                assistant.stopReason == ai::StopReason::Aborted) {
                if (assistant.errorMessage) host.errorMessage = *assistant.errorMessage;
                host.emit(EvTurnEnd{AgentMessage{assistant}, {}});
                host.emit(EvAgentEnd{host.newMessages});
                return;
            }

            const auto toolCalls = collectToolCalls(assistant);
            std::vector<AgentMessage> toolResults;
            hasMoreToolCalls = false;
            if (!toolCalls.empty()) {
                const BatchResult batch = executeToolCalls(host, assistant, toolCalls, context);
                toolResults = batch.messages;
                hasMoreToolCalls = !batch.terminate;
                for (const auto& result : toolResults) {
                    context.push_back(result);
                    host.newMessages.push_back(result);
                }
            }

            host.emit(EvTurnEnd{AgentMessage{assistant}, toolResults});

            if (host.config.prepareNextTurn) {
                const auto snapshot = host.config.prepareNextTurn(TurnContext{context});
                if (snapshot) {
                    if (snapshot->context) context = *snapshot->context;
                    if (snapshot->model) host.model = *snapshot->model;
                }
            }

            bool shouldStop = false;
            if (host.config.shouldStopAfterTurn) {
                shouldStop = host.config.shouldStopAfterTurn(ShouldStopAfterTurnContext{
                    assistant,
                    toolResults,
                    context,
                    host.newMessages,
                });
            }
            if (shouldStop) {
                host.emit(EvAgentEnd{host.newMessages});
                return;
            }

            pending = host.pollSteering();
        }

        auto followUp = host.pollFollowUp();
        if (!followUp.empty()) {
            pending = std::move(followUp);
            continue;
        }
        break;
    }

    host.emit(EvAgentEnd{host.newMessages});
}

} // namespace

ai::AssistantMessage makeFailureMessage(const ai::Model& model,
                                        bool aborted,
                                        const std::string& message) {
    ai::AssistantMessage failure = makeErrorAssistant(model, message);
    failure.stopReason = aborted ? ai::StopReason::Aborted : ai::StopReason::Error;
    return failure;
}

std::vector<AgentMessage> runAgentLoop(LoopHost& host,
                                       const std::vector<AgentMessage>& contextMessages,
                                       const std::vector<AgentMessage>& prompts,
                                       bool skipInitialSteeringPoll) {
    std::vector<AgentMessage> context = contextMessages;
    for (const auto& prompt : prompts) {
        context.push_back(prompt);
        host.newMessages.push_back(prompt);
    }

    host.emit(EvAgentStart{});
    host.emit(EvTurnStart{});
    for (const auto& prompt : prompts) {
        host.emit(EvMessageStart{prompt});
        host.emit(EvMessageEnd{prompt});
    }

    runLoop(host, context, skipInitialSteeringPoll);
    return host.newMessages;
}

std::vector<AgentMessage> runAgentLoopContinue(LoopHost& host,
                                               const std::vector<AgentMessage>& contextMessages) {
    if (contextMessages.empty()) {
        throw std::logic_error("Cannot continue: no messages in context");
    }
    if (std::holds_alternative<ai::AssistantMessage>(contextMessages.back())) {
        throw std::logic_error("Cannot continue from message role: assistant");
    }

    std::vector<AgentMessage> context = contextMessages;
    host.emit(EvAgentStart{});
    host.emit(EvTurnStart{});
    runLoop(host, context, false);
    return host.newMessages;
}

} // namespace pi::agent::detail
