#pragma once

#include <pi/agent/events.hpp>
#include <optional>

namespace picpp {

// Only the prompt and tool labels can emit terminal styling.
class Repl {
public:
    explicit Repl(bool color) : color_(color) {}
    std::optional<std::string> next(const std::string& model) const;
    void render(const pi::agent::AgentEvent& event);
    void finish();

private:
    bool color_;
    bool text_ = false;
};
} // namespace picpp
