#pragma once

#include <pi/agent/tool.hpp>

#include <filesystem>
#include <memory>

namespace pi::coding_agent {

// The host selects an existing workspace. Calls accept relative UTF-8 paths
// to single-link regular text files (at most 1 MiB), never absolute paths.
std::shared_ptr<agent::AgentTool> createReadTool(const std::filesystem::path& workspace);

} // namespace pi::coding_agent
