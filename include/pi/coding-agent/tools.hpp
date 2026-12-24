#pragma once

#include <pi/agent/tool.hpp>

#include <chrono>
#include <filesystem>
#include <memory>
#include <functional>
#include <string>

namespace pi::coding_agent {

// The host selects an existing workspace. Calls accept relative UTF-8 paths
// to single-link regular text files (at most 1 MiB), never absolute paths.
std::shared_ptr<agent::AgentTool> createReadTool(const std::filesystem::path& workspace);

// A single, immutable preview. diff is display text with escaped control
// characters. Its contents and the call are valid for this callback only.
struct FileChange {
    agent::AgentToolCallContext call;
    std::string path;
    bool creating;
    std::string diff;
    std::size_t firstChangedLine;
};

// Called on a tool worker while this path owns its queue slot. Different
// files may prompt concurrently. Do not synchronously invoke another mutation.
// Return true to approve only this exact snapshot and this call.
using ApproveFileChange = std::function<bool(const FileChange&, const ai::CancellationToken&)>;

// Explicit opt-in: add the returned tools to AgentLoopConfig::tools.
// An empty approver is rejected. Cancellation is cooperative up to publication.
std::shared_ptr<agent::AgentTool> createWriteTool(const std::filesystem::path& workspace,
                                                  ApproveFileChange approve);
std::shared_ptr<agent::AgentTool> createEditTool(const std::filesystem::path& workspace,
                                                 ApproveFileChange approve);

struct BashOptions {
    // Use /bin/bash or Git for Windows by default. A custom path must be absolute.
    std::filesystem::path shellPath;
    std::chrono::milliseconds maxTimeout{10000};
};

struct BashRequest {
    agent::AgentToolCallContext call;
    std::filesystem::path workspace;
    std::filesystem::path shellPath;
    std::chrono::milliseconds timeout;
    std::string warning;
};

// Show the complete command, location and warning. Approve one invocation
// only. Return false on dismissal. This is not a filesystem sandbox.
using ApproveBash = std::function<bool(const BashRequest&, const ai::CancellationToken&)>;

std::shared_ptr<agent::AgentTool> createBashTool(const std::filesystem::path& workspace,
                                                 ApproveBash approve, BashOptions options = {});

} // namespace pi::coding_agent
