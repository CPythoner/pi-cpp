#include <pi/coding-agent/coding_agent.hpp>
#include <pi/coding-agent/tools.hpp>

#include <utility>

namespace pi::coding_agent {
namespace {

agent::AgentLoopConfig withWorkspace(const std::filesystem::path& workspace,
                                     agent::AgentLoopConfig config) {
    config.tools.push_back(createReadTool(workspace));
    return config;
}

} // namespace

CodingAgent::CodingAgent(const std::filesystem::path& workspace, agent::AgentLoopConfig config,
                         agent::AgentOptions options)
    : runtime_(withWorkspace(workspace, std::move(config)), std::move(options)) {}

} // namespace pi::coding_agent
