#pragma once

#include <pi/agent/tool.hpp>
#include <filesystem>
#include <functional>
#include <optional>

namespace pi::coding_agent {

// Internal boundary for a host-selected directory and untrusted tool paths.
class Workspace {
public:
    explicit Workspace(const std::filesystem::path& root);
    std::optional<std::string> readTextIfPresent(const std::string& path,
                                                  const ai::CancellationToken& signal) const;
    std::string readText(const std::string& path, const ai::CancellationToken& signal) const;

    // Plan and approve the exact replacement while holding this path's slot.
    using Plan = std::function<std::string(const std::optional<std::string>&)>;
    void mutate(const std::string& path, const ai::CancellationToken& signal, const Plan& plan) const;

private:
    struct Root;
    std::shared_ptr<const Root> root_;
};

} // namespace pi::coding_agent
