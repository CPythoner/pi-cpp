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

std::vector<std::size_t> SessionDocument::branch(const std::optional<std::string>& id) const {
    if (!skippedLines.empty()) throw std::runtime_error("cannot traverse damaged session");
    std::vector<std::size_t> path;
    if (entries.empty() || (!id && !leaf)) return path;
    auto wanted = id ? nlohmann::json(*id) : entries.at(*leaf).wire.at("id");
    // Parsing guarantees that parents precede their children.
    for (auto i = entries.size(); i > 0 && !wanted.is_null(); --i) {
        const auto& row = entries[i - 1].wire;
        if (row.at("id") != wanted) continue;
        path.push_back(i - 1);
        wanted = row.at("parentId");
    }
    std::reverse(path.begin(), path.end());
    return path;
}

std::vector<std::size_t> SessionDocument::abandoned(const std::string& targetId) const {
    auto current = branch();
    const auto target = branch(targetId);
    if (target.empty()) throw std::runtime_error("unknown entry id");
    const auto common = std::mismatch(current.begin(), current.end(), target.begin(), target.end());
    current.erase(current.begin(), common.first);
    return current;
}

SessionContext SessionDocument::context() const {
    if (!skippedLines.empty()) throw std::runtime_error("cannot resume damaged session");
    SessionContext result;
    const auto path = branch();
    auto compaction = path.end();
    for (auto it = path.begin(); it != path.end(); ++it) {
        const auto& row = entries[*it].wire;
        auto kind = entries[*it].kind;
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
        const auto& summary = entries[*compaction];
        result.messages.emplace_back(agent::CompactionSummaryMessage{
            summary.wire.at("summary").get<std::string>(), summary.timestampMillis});
        start = std::find_if(path.begin(), compaction, [&](std::size_t index) {
            return entries[index].wire.at("id") == summary.wire.at("firstKeptEntryId");
        });
    }
    // Compaction rows are metadata. Only the last summary above is emitted.
    for (auto it = start; it != path.end(); ++it)
        addMessage(result, entries[*it]);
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
