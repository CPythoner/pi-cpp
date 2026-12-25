#pragma once

#include <pi/coding-agent/session.hpp>
#include <set>

namespace pi::coding_agent::summary_detail {
struct Files {
    std::set<std::string> read;
    std::set<std::string> modified;

    void merge(const nlohmann::json& details, const char* key, std::set<std::string>& paths) {
        if (!details.contains(key) || !details.at(key).is_array()) return;
        for (const auto& path : details.at(key))
            if (path.is_string()) paths.insert(path.get<std::string>());
    }

    void collect(const SessionEntry& entry, SessionEntryKind summaries = SessionEntryKind::BranchSummary) {
        const auto& row = entry.wire;
        if (entry.kind == summaries && !row.value("fromHook", false) && row.contains("details")) {
            merge(row.at("details"), "readFiles", read);
            merge(row.at("details"), "modifiedFiles", modified);
        }
        if (entry.kind != SessionEntryKind::Message || row.at("message").at("role") != "assistant") return;
        for (const auto& block : row.at("message").at("content")) {
            if (block.value("type", "") != "toolCall" || !block.contains("arguments")) continue;
            const auto& args = block.at("arguments");
            if (!args.contains("path") || !args.at("path").is_string()) continue;
            const auto path = args.at("path").get<std::string>();
            if (block.at("name") == "read") read.insert(path);
            if (block.at("name") == "write" || block.at("name") == "edit") modified.insert(path);
        }
    }
};

std::string transcriptLine(const SessionEntry& entry, bool includeResults = false);
void appendFiles(std::string& text, const std::string& tag, const std::set<std::string>& files);
std::string summarize(const agent::AgentLoopConfig& cfg, const ai::Context& context,
                      const std::shared_ptr<ai::CancellationToken>& cancellation,
                      std::int64_t maxTokens = 2048);
} // namespace pi::coding_agent::summary_detail
