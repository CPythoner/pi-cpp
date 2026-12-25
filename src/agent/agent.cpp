#include <pi/agent/agent.hpp>

#include "agent/agent_loop.hpp"
#include "agent/time.hpp"

#include <pi/ai/cancellation.hpp>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace pi::agent {
namespace {

template <class... Ts>
struct Overload : Ts... {
    using Ts::operator()...;
};
template <class... Ts>
Overload(Ts...) -> Overload<Ts...>;

void applyEventToState(AgentState& state, const AgentEvent& event) {
    std::visit(
        Overload{
            [](const EvAgentStart&) {},
            [&state](const EvAgentEnd&) { state.streamingMessage.reset(); },
            [](const EvTurnStart&) {},
            [&state](const EvTurnEnd& value) {
                if (const auto* assistant = std::get_if<ai::AssistantMessage>(&value.message)) {
                    if (assistant->errorMessage) state.errorMessage = *assistant->errorMessage;
                }
            },
            [&state](const EvMessageStart& value) {
                state.streamingMessage = value.message;
            },
            [&state](const EvMessageUpdate& value) {
                state.streamingMessage = value.message;
            },
            [&state](const EvMessageEnd& value) {
                state.streamingMessage.reset();
                state.messages.push_back(value.message);
            },
            [&state](const EvToolExecutionStart& value) {
                state.pendingToolCalls.insert(value.toolCallId);
            },
            [](const EvToolExecutionUpdate&) {},
            [&state](const EvToolExecutionEnd& value) {
                state.pendingToolCalls.erase(value.toolCallId);
            },
        },
        event);
}

} // namespace

struct Agent::Impl : std::enable_shared_from_this<Agent::Impl> {
    using SubscriptionId = Agent::SubscriptionId;
    using Listener = Agent::Listener;

    Impl(AgentLoopConfig config, AgentOptions options)
        : config_(std::move(config)),
          options_(std::move(options)),
          steering_(options_.steeringMode),
          followUp_(options_.followUpMode) {
        if (config_.model.id.empty()) {
            throw std::invalid_argument("Agent requires a model with a non-empty id");
        }
        if (!config_.streamFn && !config_.provider) {
            throw std::invalid_argument("Agent requires either streamFn or provider");
        }

        std::set<std::string> toolNames;
        for (const auto& tool : config_.tools) {
            if (!tool) {
                throw std::invalid_argument("Agent tools must not be null");
            }
            if (!toolNames.insert(tool->name()).second) {
                throw std::invalid_argument("Duplicate tool name: " + tool->name());
            }
        }

        state_.model = config_.model;
        state_.systemPrompt = config_.systemPrompt;
        state_.tools = config_.tools;
        state_.messages = options_.initialMessages;
        state_.steeringMode = options_.steeringMode;
        state_.followUpMode = options_.followUpMode;
    }

    void shutdown() noexcept {
        closing_.store(true);
        try {
            abort();
        } catch (...) {
            // Cancellation was requested even if a registered callback threw.
        }
        std::unique_lock<std::mutex> lock(mutex_);
        if (!worker_.joinable()) return;
        if (worker_.get_id() == std::this_thread::get_id()) {
            // The worker holds a strong reference until runBody has returned.
            // Joining this thread from its own listener would deadlock.
            worker_.detach();
        } else {
            idleCv_.wait(lock, [this] { return !active_; });
            lock.unlock();
            worker_.join();
        }
    }

    std::future<void> prompt(ai::UserContent content) {
        ai::UserMessage message;
        message.content = std::move(content);
        message.timestamp = detail::nowMillis();

        std::lock_guard<std::mutex> lock(mutex_);
        if (switching_) throw std::logic_error("Model switch in progress");
        if (active_) {
            throw std::logic_error(
                "Agent is already processing a prompt. Use steer() or followUp() to queue messages, "
                "or wait for completion.");
        }
        joinFinishedWorkerLocked();

        std::vector<AgentMessage> context = state_.messages;
        return startRunLocked(std::move(context), {AgentMessage{message}}, false, false);
    }

    std::future<void> prompt(std::string text) {
        ai::TextContent textContent;
        textContent.text = std::move(text);
        ai::UserContent content{std::vector<ai::ContentBlock>{ai::ContentBlock{textContent}}};
        return prompt(std::move(content));
    }

    std::future<void> continueRun() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (switching_) throw std::logic_error("Model switch in progress");
        if (active_) {
            throw std::logic_error("Agent is already processing. Wait for completion before continuing.");
        }
        joinFinishedWorkerLocked();

        if (state_.messages.empty()) {
            throw std::logic_error("No messages to continue from");
        }

        const std::vector<AgentMessage> context = state_.messages;
        if (std::holds_alternative<ai::AssistantMessage>(state_.messages.back())) {
            auto steering = steering_.drain();
            if (!steering.empty()) {
                return startRunLocked(context, std::move(steering), false, true);
            }

            auto followUps = followUp_.drain();
            if (!followUps.empty()) {
                return startRunLocked(context, std::move(followUps), false, false);
            }

            throw std::logic_error("Cannot continue from message role: assistant");
        }

        return startRunLocked(context, {}, true, false);
    }

    void switchModel(AgentLoopConfig& target, const std::function<void(const ai::Model&)>& beforeCommit) {
        if (target.model.id.empty() || (!target.streamFn && !target.provider))
            throw std::invalid_argument("Expected a model and provider binding");
        auto selected = target.model;
        std::unique_lock<std::mutex> lock(mutex_);
        if (active_ || switching_) throw std::logic_error("Cannot switch model while busy");
        switching_ = true;
        lock.unlock();
        try {
            if (target.getApiKey && target.getApiKey(selected.provider).empty() &&
                (!target.apiKey || target.apiKey->empty()))
                throw std::invalid_argument("Missing API key for model");
            if (beforeCommit) beforeCommit(selected);
        } catch (...) {
            lock.lock();
            switching_ = false;
            throw;
        }
        lock.lock();
        // No more user callbacks or allocations. Release old provider and
        // callback objects in the caller, after the state lock is released.
        state_.model = std::move(selected);
        state_.errorMessage.reset();
        config_.model = std::move(target.model);
        config_.provider.swap(target.provider);
        config_.streamFn.swap(target.streamFn);
        config_.apiKey.swap(target.apiKey);
        config_.getApiKey.swap(target.getApiKey);
        config_.headers.swap(target.headers);
        config_.temperature = target.temperature;
        config_.maxTokens = target.maxTokens;
        config_.inference = std::move(target.inference);
        switching_ = false;
    }

    void steer(AgentMessage message) { steering_.enqueue(std::move(message)); }

    void followUp(AgentMessage message) { followUp_.enqueue(std::move(message)); }

    void abort() {
        std::shared_ptr<ai::CancellationToken> token;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            token = token_;
        }
        if (token) token->request();
    }

    void reset() {
        std::lock_guard<std::mutex> lock(mutex_);
        state_.messages.clear();
        state_.isStreaming = false;
        state_.streamingMessage.reset();
        state_.pendingToolCalls.clear();
        state_.errorMessage.reset();
        steering_.clear();
        followUp_.clear();
    }

    void waitForIdle() {
        std::unique_lock<std::mutex> lock(mutex_);
        if (!active_) return;
        if (worker_.joinable() && worker_.get_id() == std::this_thread::get_id()) {
            throw std::logic_error("waitForIdle() must not be called from an agent listener");
        }
        idleCv_.wait(lock, [this] { return !active_; });
    }

    SubscriptionId subscribe(Listener listener) {
        std::lock_guard<std::mutex> lock(mutex_);
        const SubscriptionId id = nextSubscriptionId_++;
        listeners_.emplace(id, std::move(listener));
        return id;
    }

    void unsubscribe(SubscriptionId id) {
        std::lock_guard<std::mutex> lock(mutex_);
        listeners_.erase(id);
    }

    AgentState state() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return state_;
    }

    bool isStreaming() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return state_.isStreaming;
    }

private:
    void joinFinishedWorkerLocked() {
        if (worker_.joinable()) {
            worker_.join();
        }
    }

    std::future<void> startRunLocked(std::vector<AgentMessage> contextMessages,
                                     std::vector<AgentMessage> prompts,
                                     bool continuation,
                                     bool skipInitialSteeringPoll) {
        auto promise = std::make_shared<std::promise<void>>();
        std::future<void> future = promise->get_future();
        auto token = std::make_shared<ai::CancellationToken>();

        token_ = token;
        active_ = true;
        state_.isStreaming = true;
        state_.streamingMessage.reset();
        state_.errorMessage.reset();
        state_.pendingToolCalls.clear();

        try {
            worker_ = std::thread(
                [self = shared_from_this(),
                 promise,
                 token,
                 contextMessages = std::move(contextMessages),
                 prompts = std::move(prompts),
                 continuation,
                 skipInitialSteeringPoll]() mutable {
                    self->runBody(std::move(contextMessages),
                                  std::move(prompts),
                                  continuation,
                                  skipInitialSteeringPoll,
                                  token,
                                  promise);
                });
        } catch (...) {
            token_.reset();
            active_ = false;
            state_.isStreaming = false;
            throw;
        }

        return future;
    }

    void runBody(std::vector<AgentMessage> contextMessages,
                 std::vector<AgentMessage> prompts,
                 bool continuation,
                 bool skipInitialSteeringPoll,
                 const std::shared_ptr<ai::CancellationToken>& token,
                 const std::shared_ptr<std::promise<void>>& promise) {
        detail::LoopHost host;
        host.config = config_;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            host.model = state_.model;
            host.systemPrompt = state_.systemPrompt;
        }
        host.signal = token;
        host.emit = [this](const AgentEvent& event) {
            emitEvent(event, false);
            if (closing_.load()) throw std::runtime_error("Agent closed");
        };
        host.pollSteering = [this]() {
            if (config_.getSteeringMessages) return config_.getSteeringMessages();
            return steering_.drain();
        };
        host.pollFollowUp = [this]() {
            if (config_.getFollowUpMessages) return config_.getFollowUpMessages();
            return followUp_.drain();
        };

        try {
            if (continuation) {
                detail::runAgentLoopContinue(host, contextMessages);
            } else {
                detail::runAgentLoop(host, contextMessages, prompts, skipInitialSteeringPoll);
            }
        } catch (const std::exception& error) {
            handleRunFailure(token->requested(), error.what());
        } catch (...) {
            handleRunFailure(token->requested(), "Unknown agent run error");
        }

        {
            std::lock_guard<std::mutex> lock(mutex_);
            state_.model = host.model;
            active_ = false;
            state_.isStreaming = false;
            state_.streamingMessage.reset();
            state_.pendingToolCalls.clear();
            token_.reset();
        }
        idleCv_.notify_all();
        promise->set_value();
    }

    void handleRunFailure(bool aborted, const std::string& message) {
        ai::Model model;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            model = state_.model;
        }

        const ai::AssistantMessage failure = detail::makeFailureMessage(model, aborted, message);
        const AgentMessage failureMessage{failure};

        emitEvent(EvMessageStart{failureMessage}, true);
        emitEvent(EvMessageEnd{failureMessage}, true);
        emitEvent(EvTurnEnd{failureMessage, {}}, true);
        emitEvent(EvAgentEnd{std::vector<AgentMessage>{failureMessage}}, true);
    }

    void emitEvent(const AgentEvent& event, bool swallowListenerErrors) {
        std::vector<Listener> listeners;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            applyEventToState(state_, event);
            listeners.reserve(listeners_.size());
            for (const auto& entry : listeners_) {
                listeners.push_back(entry.second);
            }
        }

        std::exception_ptr listenerError;
        {
            std::lock_guard<std::mutex> emitLock(emitMutex_);
            for (const auto& listener : listeners) {
                if (closing_.load()) break;
                if (!listener) continue;
                try {
                    listener(event);
                } catch (...) {
                    if (!listenerError) listenerError = std::current_exception();
                    if (!swallowListenerErrors) break;
                }
            }
        }

        if (listenerError && !swallowListenerErrors) {
            std::rethrow_exception(listenerError);
        }
    }

    AgentLoopConfig config_;
    AgentOptions options_;
    mutable std::mutex mutex_;
    mutable std::mutex emitMutex_;
    std::condition_variable idleCv_;

    AgentState state_;
    std::map<SubscriptionId, Listener> listeners_;
    SubscriptionId nextSubscriptionId_ = 1;

    detail::PendingMessageQueue steering_;
    detail::PendingMessageQueue followUp_;

    std::thread worker_;
    std::atomic<bool> closing_{false};
    bool active_ = false;
    bool switching_ = false;
    std::shared_ptr<ai::CancellationToken> token_;
};

Agent::Agent(AgentLoopConfig config, AgentOptions options)
    : impl_(std::make_shared<Impl>(std::move(config), std::move(options))) {}

Agent::~Agent() {
    impl_->shutdown();
}

std::future<void> Agent::prompt(ai::UserContent content) {
    return impl_->prompt(std::move(content));
}

std::future<void> Agent::prompt(std::string text) {
    return impl_->prompt(std::move(text));
}

std::future<void> Agent::continueRun() {
    return impl_->continueRun();
}

void Agent::switchModel(AgentLoopConfig target,
                        const std::function<void(const ai::Model&)>& beforeCommit) {
    auto self = impl_;
    self->switchModel(target, beforeCommit);
}

void Agent::steer(AgentMessage message) {
    impl_->steer(std::move(message));
}

void Agent::followUp(AgentMessage message) {
    impl_->followUp(std::move(message));
}

void Agent::abort() {
    impl_->abort();
}

void Agent::reset() {
    impl_->reset();
}

void Agent::waitForIdle() {
    impl_->waitForIdle();
}

Agent::SubscriptionId Agent::subscribe(Listener listener) {
    return impl_->subscribe(std::move(listener));
}

void Agent::unsubscribe(SubscriptionId id) {
    impl_->unsubscribe(id);
}

AgentState Agent::state() const {
    return impl_->state();
}

bool Agent::isStreaming() const {
    return impl_->isStreaming();
}

} // namespace pi::agent
