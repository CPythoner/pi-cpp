#include "agent/convert_to_llm.hpp"

#include "agent/time.hpp"

#include <set>
#include <string>
#include <utility>
#include <vector>

namespace pi::agent::detail {

std::vector<ai::Message> defaultConvertToLlm(const std::vector<AgentMessage>& messages) {
    std::vector<ai::Message> converted;
    converted.reserve(messages.size());
    for (const auto& message : messages) {
        std::visit(
            [&converted](const auto& value) {
                using T = std::decay_t<decltype(value)>;
                if constexpr (std::is_same_v<T, ai::UserMessage> ||
                              std::is_same_v<T, ai::AssistantMessage> ||
                              std::is_same_v<T, ai::ToolResultMessage>) {
                    converted.emplace_back(value);
                }
            },
            message);
    }
    return converted;
}

namespace {

ai::ToolResultMessage makeSyntheticToolResult(const ai::ToolCall& call) {
    ai::TextContent text;
    text.text = "No result provided";

    ai::ToolResultMessage result;
    result.toolCallId = call.id;
    result.toolName = call.name;
    result.content = {ai::ContentBlock{text}};
    result.details = nlohmann::json::object();
    result.isError = true;
    result.timestamp = nowMillis();
    return result;
}

} // namespace

std::vector<ai::Message> repairToolHistory(const std::vector<ai::Message>& messages) {
    std::vector<ai::Message> repaired;
    repaired.reserve(messages.size());

    std::vector<ai::ToolCall> pendingToolCalls;
    std::set<std::string> existingToolResultIds;

    const auto insertSyntheticToolResults = [&]() {
        for (const auto& call : pendingToolCalls) {
            if (existingToolResultIds.count(call.id) != 0) continue;
            repaired.emplace_back(makeSyntheticToolResult(call));
        }
        pendingToolCalls.clear();
        existingToolResultIds.clear();
    };

    for (const auto& message : messages) {
        if (const auto* assistant = std::get_if<ai::AssistantMessage>(&message)) {
            insertSyntheticToolResults();

            if (assistant->stopReason == ai::StopReason::Error ||
                assistant->stopReason == ai::StopReason::Aborted) {
                continue;
            }

            for (const auto& block : assistant->content) {
                if (const auto* call = std::get_if<ai::ToolCall>(&block)) {
                    pendingToolCalls.push_back(*call);
                }
            }
            if (!pendingToolCalls.empty()) {
                existingToolResultIds.clear();
            }
            repaired.emplace_back(*assistant);
        } else if (const auto* toolResult = std::get_if<ai::ToolResultMessage>(&message)) {
            existingToolResultIds.insert(toolResult->toolCallId);
            repaired.emplace_back(*toolResult);
        } else if (const auto* user = std::get_if<ai::UserMessage>(&message)) {
            insertSyntheticToolResults();
            repaired.emplace_back(*user);
        } else {
            repaired.emplace_back(message);
        }
    }

    insertSyntheticToolResults();
    return repaired;
}

} // namespace pi::agent::detail
