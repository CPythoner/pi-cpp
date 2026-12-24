#include <pi/coding-agent/session.hpp>

#include <algorithm>
#include <stdexcept>

namespace pi::coding_agent {
namespace {
using Kind = SessionEntryKind;

void addMessage(SessionContext& context, const SessionEntry& entry) {
    const auto& row = entry.wire;
    if (entry.kind == Kind::Message) {
        try {
            auto message = row.at("message");
            if (message.at("role") == "bashExecution" && message.contains("exitCode") &&
                message.at("exitCode").is_null())
                message.erase("exitCode");
            context.messages.push_back(message.get<agent::AgentMessage>());
        } catch (const std::exception&) {
            throw std::runtime_error("unsupported session message");
        }
    } else if (entry.kind == Kind::CustomMessage) {
        context.messages.emplace_back(agent::CustomMessage{
            row.at("customType").get<std::string>(), row.at("content").get<ai::UserContent>(),
            row.value("details", nlohmann::json{}), row.at("display").get<bool>(),
            entry.timestampMillis});
    } else if (entry.kind == Kind::BranchSummary && row.at("summary") != "") {
        context.messages.emplace_back(
            agent::BranchSummaryMessage{row.at("summary").get<std::string>(), entry.timestampMillis});
    }
}

ai::UserMessage asUser(ai::UserContent content, std::int64_t time) {
    if (auto* text = std::get_if<std::string>(&content))
        return {std::vector<ai::ContentBlock>{ai::TextContent{*text, {}}}, time};
    return {std::move(content), time};
}

std::string bashText(const agent::BashExecutionMessage& msg) {
    auto text = "Ran `" + msg.command + "`\n";
    text += msg.output.empty() ? "(no output)" : "```\n" + msg.output + "\n```";
    if (msg.cancelled)
        text += "\n\n(command cancelled)";
    else if (msg.exitCode)
        text += "\n\nCommand exited with code " + std::to_string(msg.exitCode);
    if (msg.truncated && msg.fullOutputPath)
        text += "\n\n[Output truncated. Full output: " + *msg.fullOutputPath + "]";
    return text;
}
} // namespace

SessionContext SessionDocument::context() const {
    if (!skippedLines.empty()) throw std::runtime_error("cannot resume damaged session");
    SessionContext result;
    if (entries.empty()) return result;
    // Parents precede their children. Walk backwards once without including siblings.
    std::vector<const SessionEntry*> path;
    auto wanted = entries.back().wire.at("id");
    for (auto it = entries.rbegin(); it != entries.rend() && !wanted.is_null(); ++it) {
        if (it->wire.at("id") != wanted) continue;
        path.push_back(&*it);
        wanted = it->wire.at("parentId");
    }
    std::reverse(path.begin(), path.end());
    auto compaction = path.end();
    for (auto it = path.begin(); it != path.end(); ++it) {
        const auto& row = (*it)->wire;
        auto kind = (*it)->kind;
        if (kind == Kind::ThinkingLevelChange)
            result.thinkingLevel = row.at("thinkingLevel").get<std::string>();
        if (kind == Kind::ModelChange)
            result.model = ModelSelection{row.at("provider"), row.at("modelId")};
        if (kind == Kind::Message && row.at("message").at("role") == "assistant") {
            const auto& msg = row.at("message");
            result.model = ModelSelection{msg.at("provider"), msg.at("model")};
        }
        if (kind == Kind::Compaction) compaction = it;
    }
    auto start = path.begin();
    if (compaction != path.end()) {
        const auto& summary = **compaction;
        result.messages.emplace_back(agent::CompactionSummaryMessage{
            summary.wire.at("summary").get<std::string>(), summary.timestampMillis});
        start = std::find_if(path.begin(), compaction, [&](const auto* entry) {
            return entry->wire.at("id") == summary.wire.at("firstKeptEntryId");
        });
    }
    // Compaction rows are metadata. Only the last summary above is emitted.
    for (auto it = start; it != path.end(); ++it)
        addMessage(result, **it);
    return result;
}

std::vector<ai::Message> sessionToLlm(const std::vector<agent::AgentMessage>& messages) {
    std::vector<ai::Message> result;
    for (const auto& message : messages) {
        std::visit(
            [&](const auto& msg) {
                using T = std::decay_t<decltype(msg)>;
                if constexpr (std::is_same_v<T, agent::BashExecutionMessage>) {
                    if (!msg.excludeFromContext)
                        result.emplace_back(asUser(bashText(msg), msg.timestamp));
                } else if constexpr (std::is_same_v<T, agent::CustomMessage>) {
                    result.emplace_back(asUser(msg.content, msg.timestamp));
                } else if constexpr (std::is_same_v<T, agent::CompactionSummaryMessage>) {
                    result.emplace_back(asUser("The conversation history before this point was "
                                               "compacted into the following summary:\n\n<summary>\n" +
                                                   msg.summary + "\n</summary>",
                                               msg.timestamp));
                } else if constexpr (std::is_same_v<T, agent::BranchSummaryMessage>) {
                    result.emplace_back(asUser("The following is a summary of a branch that this "
                                               "conversation came back from:\n\n<summary>\n" +
                                                   msg.summary + "</summary>",
                                               msg.timestamp));
                } else {
                    result.emplace_back(msg);
                }
            },
            message);
    }
    return result;
}
} // namespace pi::coding_agent
