#pragma once

#include <pi/ai/cancellation.hpp>
#include <pi/ai/message.hpp>

#include <nlohmann/json.hpp>

#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace pi::agent {

enum class ToolExecutionMode {
    Parallel,
    Sequential,
};

// Final or partial result produced by a tool.
struct AgentToolResult {
    // Text or image content returned to the model.
    std::vector<ai::ContentBlock> content;
    // Arbitrary structured details for logs or UI rendering.
    nlohmann::json details = nlohmann::json::object();
    // Hint that the agent should stop after the current tool batch. Early
    // termination only happens when every finalized tool result in the batch
    // sets this to true.
    bool terminate = false;
};

inline void to_json(nlohmann::json& j, const AgentToolResult& result) {
    j["content"] = result.content;
    j["details"] = result.details;
    if (result.terminate) j["terminate"] = true;
}

inline void from_json(const nlohmann::json& j, AgentToolResult& result) {
    result.content = j.value("content", std::vector<ai::ContentBlock>{});
    result.details = j.contains("details") ? j.at("details") : nlohmann::json::object();
    result.terminate = j.value("terminate", false);
}

// Validated arguments and identity for one tool call invocation.
struct AgentToolCallContext {
    std::string toolCallId;
    std::string toolName;
    nlohmann::json args;
};

// Raised by a tool to produce an error tool result whose text is what().
class AgentToolError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Callback used by tools to stream partial execution updates. It is scoped to
// the current execute() invocation; calls made after execute() returns are
// ignored by the agent loop.
using AgentToolUpdateCallback = std::function<void(const AgentToolResult& partialResult)>;

// Tool definition used by the agent runtime.
class AgentTool {
public:
    virtual ~AgentTool() = default;

    AgentTool() = default;
    AgentTool(const AgentTool&) = delete;
    AgentTool& operator=(const AgentTool&) = delete;
    AgentTool(AgentTool&&) = delete;
    AgentTool& operator=(AgentTool&&) = delete;

    // Unique tool name. Two tools with the same name make Agent construction
    // throw std::invalid_argument.
    virtual std::string name() const = 0;
    // Human-readable label for UI display.
    virtual std::string label() const = 0;
    virtual std::string description() const = 0;
    // JSON Schema object describing the accepted arguments.
    virtual nlohmann::json parameters() const = 0;

    // Per-tool execution mode override. Defaults to Parallel.
    virtual ToolExecutionMode executionMode() const { return ToolExecutionMode::Parallel; }

    // Optional compatibility shim applied to raw tool-call arguments before
    // schema validation. The default is the identity.
    virtual nlohmann::json prepareArguments(const nlohmann::json& args) const { return args; }

    // Execute the tool call. Throw on failure instead of encoding errors in
    // content. The agent converts any thrown exception into an error tool result.
    virtual AgentToolResult execute(
        const AgentToolCallContext& context,
        const ai::CancellationToken& signal,
        const AgentToolUpdateCallback& onUpdate) = 0;
};

} // namespace pi::agent
