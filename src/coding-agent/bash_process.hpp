#pragma once

#include <pi/coding-agent/tools.hpp>
#include <string_view>

namespace pi::coding_agent::detail {

// The backend calls observe at least once per poll, even on silence. Any
// exception unwinds through the platform process-tree owner.
class BashProcess {
public:
    BashProcess(const std::filesystem::path& root, const std::filesystem::path& shell);
    int run(const std::string& command, const std::function<void(std::string_view)>& observe) const;
    const std::filesystem::path workspace;
    const std::filesystem::path executable;

private:
    struct Location;
    std::shared_ptr<const Location> location_;
};

} // namespace pi::coding_agent::detail
