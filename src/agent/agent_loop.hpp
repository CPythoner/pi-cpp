#pragma once

#include <pi/agent/agent.hpp>

#include <pi/ai/cancellation.hpp>

#include <cstddef>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace pi::agent::detail {

class PendingMessageQueue {
public:
    explicit PendingMessageQueue(QueueMode mode = QueueMode::OneAtATime) : mode_(mode) {}

    void setMode(QueueMode mode) {
        std::lock_guard<std::mutex> lock(mutex_);
        mode_ = mode;
    }

    QueueMode mode() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return mode_;
    }

    void enqueue(AgentMessage message) {
        std::lock_guard<std::mutex> lock(mutex_);
        messages_.push_back(std::move(message));
    }

    bool hasItems() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return !messages_.empty();
    }

    std::vector<AgentMessage> drain() {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<AgentMessage> drained;
        if (messages_.empty()) return drained;

        if (mode_ == QueueMode::All) {
            drained.assign(std::make_move_iterator(messages_.begin()),
                           std::make_move_iterator(messages_.end()));
            messages_.clear();
            return drained;
        }

        drained.push_back(std::move(messages_.front()));
        messages_.pop_front();
        return drained;
    }

    void clear() {
        std::lock_guard<std::mutex> lock(mutex_);
        messages_.clear();
    }

private:
    mutable std::mutex mutex_;
    std::deque<AgentMessage> messages_;
    QueueMode mode_;
};

// Per-run state shared with the loop implementation. Only valid during a run.
struct LoopHost {
    AgentLoopConfig config;
    ai::Model model;
    std::optional<std::string> systemPrompt;
    std::shared_ptr<ai::CancellationToken> signal;
    std::function<void(const AgentEvent&)> emit;
    std::function<std::vector<AgentMessage>()> pollSteering;
    std::function<std::vector<AgentMessage>()> pollFollowUp;
    std::vector<AgentMessage> newMessages;
    std::optional<std::string> errorMessage;
};

// Starts a run with new prompt messages already appended to the loop context.
// The prompt messages receive message_start/message_end events.
std::vector<AgentMessage> runAgentLoop(LoopHost& host,
                                       const std::vector<AgentMessage>& contextMessages,
                                       const std::vector<AgentMessage>& prompts,
                                       bool skipInitialSteeringPoll);

// Continues an existing context without adding a prompt message.
std::vector<AgentMessage> runAgentLoopContinue(LoopHost& host,
                                               const std::vector<AgentMessage>& contextMessages);

ai::AssistantMessage makeFailureMessage(const ai::Model& model,
                                        bool aborted,
                                        const std::string& message);

} // namespace pi::agent::detail
