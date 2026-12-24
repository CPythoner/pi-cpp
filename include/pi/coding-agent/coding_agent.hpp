#pragma once

#include <pi/agent/agent.hpp>
#include <pi/coding-agent/system_prompt.hpp>

#include <filesystem>

namespace pi::coding_agent {

// Adds read to the host's tools. Provider, callbacks and queues belong to
// the same Agent instance. No command execution or write access is added.
class CodingAgent {
public:
    CodingAgent(const std::filesystem::path& workspace, agent::AgentLoopConfig config,
                agent::AgentOptions options = {});

    // Explicitly build a system prompt after registering read. The original
    // constructor above continues to forward config.systemPrompt unchanged.
    CodingAgent(const std::filesystem::path& workspace, agent::AgentLoopConfig config,
                agent::AgentOptions options, const SystemPromptOptions& prompt);

    agent::Agent& agent() noexcept { return runtime_; }
    const agent::Agent& agent() const noexcept { return runtime_; }

private:
    agent::Agent runtime_;
};

} // namespace pi::coding_agent
