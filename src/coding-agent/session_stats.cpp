#include "usage.hpp"

#include <cmath>
#include <limits>
#include <stdexcept>

namespace pi::coding_agent {
namespace usage_detail {
using Json = nlohmann::json;
using Kind = SessionEntryKind;

namespace {
// JavaScript string.length counts UTF-16 code units. Parsed JSON strings are valid UTF-8.
std::size_t units(const std::string& text) {
    std::size_t n = 0;
    for (unsigned char c : text) {
        if ((c & 0xc0) != 0x80) ++n;
        if (c >= 0xf0) ++n;
    }
    return n;
}

std::size_t lengthOf(const Json& value) {
    return units(value.get_ref<const std::string&>());
}

std::size_t estimateMessage(const Json& msg) {
    const auto role = msg.value("role", "");
    if (role == "branchSummary" || role == "compactionSummary")
        return (lengthOf(msg.at("summary")) + 3) / 4;
    if (role == "bashExecution")
        return (lengthOf(msg.at("command")) + lengthOf(msg.at("output")) + 3) / 4;
    if (!msg.contains("content")) return 0;
    const auto& content = msg.at("content");
    if (content.is_string()) return (lengthOf(content) + 3) / 4;
    std::size_t chars = 0;
    for (const auto& block : content) {
        const auto& type = block.at("type");
        if (type == "text") chars += lengthOf(block.at("text"));
        if (type == "image") chars += 4800;
        if (type == "thinking") chars += lengthOf(block.at("thinking"));
        if (type == "toolCall")
            chars += lengthOf(block.at("name")) + units(block.at("arguments").dump());
    }
    return (chars + 3) / 4;
}

} // namespace

std::size_t estimate(const SessionEntry& entry) {
    const auto& row = entry.wire;
    if (entry.kind == Kind::Compaction || entry.kind == Kind::BranchSummary)
        return (lengthOf(row.at("summary")) + 3) / 4;
    if (entry.kind == Kind::Message) return estimateMessage(row.at("message"));
    if (entry.kind == Kind::CustomMessage) return estimateMessage(row);
    return 0;
}

std::int64_t add(std::int64_t a, std::int64_t b) {
    if (a < 0 || b < 0 || b > std::numeric_limits<std::int64_t>::max() - a)
        throw std::runtime_error("invalid session token count");
    return a + b;
}

std::int64_t usage(const SessionEntry& entry) {
    if (entry.kind != Kind::Message) return 0;
    const auto& msg = entry.wire.at("message");
    const auto stop = msg.value("stopReason", "");
    if (msg.at("role") != "assistant" || stop == "error" || stop == "aborted" ||
        !msg.contains("usage") || !msg.at("usage").is_object()) return 0;
    const auto& u = msg.at("usage");
    auto count = u.value("totalTokens", std::int64_t{0});
    if (count > 0) return count;
    count = 0;
    for (const auto* key : {"input", "output", "cacheRead", "cacheWrite"})
        count = add(count, u.value(key, std::int64_t{0}));
    return count;
}

} // namespace usage_detail

namespace {
bool waitingForMeasurement(const agent::AgentState& state, const SessionStore* store) {
    // A compacted session context always starts with its latest summary.
    if (state.messages.empty() ||
        !std::holds_alternative<agent::CompactionSummaryMessage>(state.messages.front())) return false;
    if (!store) return true;
    const auto& doc = store->document();
    const auto path = doc.branch();
    for (auto it = path.rbegin(); it != path.rend(); ++it) {
        const auto& entry = doc.entries[*it];
        if (entry.kind == SessionEntryKind::Compaction) return true;
        if (usage_detail::usage(entry) > 0) return false;
    }
    return false;
}
} // namespace

SessionStats getSessionStats(const agent::AgentState& state, const SessionStore* store) {
    using usage_detail::add;
    SessionStats stats;
    if (store) {
        stats.sessionFile = store->file();
        stats.sessionId = store->document().header.wire.at("id").get<std::string>();
    }
    stats.totalMessages = state.messages.size();
    auto& tokens = stats.tokens;
    std::int64_t measured = 0;
    std::size_t tail = 0;
    for (std::size_t i = 0; i < state.messages.size(); ++i) {
        const auto& msg = state.messages[i];
        if (std::holds_alternative<ai::UserMessage>(msg)) ++stats.userMessages;
        if (std::holds_alternative<ai::ToolResultMessage>(msg)) ++stats.toolResults;
        const auto* reply = std::get_if<ai::AssistantMessage>(&msg);
        if (!reply) continue;
        ++stats.assistantMessages;
        for (const auto& block : reply->content)
            if (std::holds_alternative<ai::ToolCall>(block)) ++stats.toolCalls;

        const auto& u = reply->usage;
        tokens.input = add(tokens.input, u.input);
        tokens.output = add(tokens.output, u.output);
        tokens.cacheRead = add(tokens.cacheRead, u.cacheRead);
        tokens.cacheWrite = add(tokens.cacheWrite, u.cacheWrite);
        if (u.cost.total < 0 || !std::isfinite(stats.cost + u.cost.total))
            throw std::runtime_error("invalid session cost");
        stats.cost += u.cost.total;

        if (reply->stopReason == ai::StopReason::Error || reply->stopReason == ai::StopReason::Aborted)
            continue;
        const auto count = u.totalTokens > 0 ? u.totalTokens
            : add(add(u.input, u.output), add(u.cacheRead, u.cacheWrite));
        if (count > 0) {
            measured = count;
            tail = i + 1;
        }
    }
    tokens.total = add(add(tokens.input, tokens.output), add(tokens.cacheRead, tokens.cacheWrite));
    if (state.model.contextWindow <= 0) return stats;
    auto& context = stats.contextUsage.emplace();
    context.contextWindow = state.model.contextWindow;
    if (waitingForMeasurement(state, store)) return stats;
    context.estimated = tail < state.messages.size();
    for (; tail < state.messages.size(); ++tail)
        measured = add(measured, usage_detail::estimateMessage(state.messages[tail]));
    context.tokens = measured;
    context.percent = static_cast<double>(measured) / static_cast<double>(context.contextWindow) * 100;
    return stats;
}
} // namespace pi::coding_agent
