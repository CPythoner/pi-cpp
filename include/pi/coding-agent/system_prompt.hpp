#pragma once

#include <pi/agent/agent.hpp>

#include <filesystem>
#include <string>
#include <vector>

namespace pi::coding_agent {

struct SystemPromptOptions {
    std::vector<std::string> guidelines;
    std::string append;
    // Only enable for a trusted workspace. Its root AGENTS.md (or AGENTS.MD)
    // will be included verbatim in the model input.
    bool loadProjectInstructions = false;
};

// Snapshot the registered tools, local date and absolute workspace. A nonempty
// config.systemPrompt replaces the default text. Does not add or execute tools.
std::string buildSystemPrompt(const std::filesystem::path& workspace,
                              const agent::AgentLoopConfig& config,
                              const SystemPromptOptions& options = {});

} // namespace pi::coding_agent
