#pragma once

#include <pi/agent/tool.hpp>
#include <filesystem>

namespace pi::coding_agent {

// Internal boundary for a host-selected directory and untrusted tool paths.
class Workspace {
public:
    explicit Workspace(const std::filesystem::path& root);
    std::string readText(const std::string& path, const ai::CancellationToken& signal) const;

private:
    struct Root;
    std::shared_ptr<const Root> root_;
};

} // namespace pi::coding_agent
