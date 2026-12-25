#pragma once

#include <pi/agent/events.hpp>
#include <optional>

namespace picpp {

struct ReplInput {
    enum class Kind { Prompt, Model, Session, New, Save, Tree, Navigate, Summarize, Fork, Compact };
    Kind kind;
    std::string text;
};

// Only the prompt and tool labels can emit terminal styling.
class Repl {
public:
    explicit Repl(bool color) : color_(color) {}
    std::optional<ReplInput> next() const;
    void render(const pi::agent::AgentEvent& event);
    void finish();

private:
    bool color_;
    bool text_ = false;
};
} // namespace picpp
