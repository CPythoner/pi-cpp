#pragma once

#include <pi/agent/message.hpp>

#include <pi/ai/message.hpp>

#include <vector>

namespace pi::agent::detail {

// Default AgentMessage -> Message conversion: pass user/assistant/toolResult
// through and filter out every other role (matching pi's default).
std::vector<ai::Message> defaultConvertToLlm(const std::vector<AgentMessage>& messages);

// LLM-boundary tool history repair, mirroring pi's transform-messages rules
// that matter for agent-authored transcripts:
//   - drop assistant messages whose stopReason is error/aborted;
//   - synthesize "No result provided" tool results for orphaned tool calls,
//     inserting them before the next assistant/user message or at the end;
//   - orphan tool results without a preceding tool call are preserved.
std::vector<ai::Message> repairToolHistory(const std::vector<ai::Message>& messages);

} // namespace pi::agent::detail
