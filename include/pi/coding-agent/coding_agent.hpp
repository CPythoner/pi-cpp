#pragma once

#include <pi/agent/agent.hpp>

#include <filesystem>

namespace pi::coding_agent {

// Adds read to the host's tools. Provider, callbacks and queues belong to
// the same Agent instance. No command execution or write access is added.
class CodingAgent {
public:
    CodingAgent(const std::filesystem::path& workspace, agent::AgentLoopConfig config,
                agent::AgentOptions options = {});

    agent::Agent& agent() noexcept { return runtime_; }
    const agent::Agent& agent() const noexcept { return runtime_; }

private:
    agent::Agent runtime_;
};

} // namespace pi::coding_agent
