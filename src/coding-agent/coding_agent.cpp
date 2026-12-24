#include <pi/coding-agent/coding_agent.hpp>
#include <pi/coding-agent/tools.hpp>

#include <utility>

namespace pi::coding_agent {
namespace {

agent::AgentLoopConfig withWorkspace(const std::filesystem::path& workspace,
                                     agent::AgentLoopConfig config,
                                     const SystemPromptOptions* prompt = nullptr) {
    config.tools.push_back(createReadTool(workspace));
    if (prompt) config.systemPrompt = buildSystemPrompt(workspace, config, *prompt);
    return config;
}

} // namespace

CodingAgent::CodingAgent(const std::filesystem::path& workspace, agent::AgentLoopConfig config,
                         agent::AgentOptions options)
    : runtime_(withWorkspace(workspace, std::move(config)), std::move(options)) {}

CodingAgent::CodingAgent(const std::filesystem::path& workspace, agent::AgentLoopConfig config,
                         agent::AgentOptions options, const SystemPromptOptions& prompt)
    : runtime_(withWorkspace(workspace, std::move(config), &prompt), std::move(options)) {}

} // namespace pi::coding_agent
