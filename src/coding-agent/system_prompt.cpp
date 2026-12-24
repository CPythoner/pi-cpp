#include <pi/coding-agent/system_prompt.hpp>

#include "workspace.hpp"

#include <algorithm>
#include <ctime>
#include <stdexcept>
#include <utility>

namespace pi::coding_agent {
namespace {
namespace fs = std::filesystem;

std::string localDate() {
    const auto now = std::time(nullptr);
    std::tm local{};
#ifdef _WIN32
    if (localtime_s(&local, &now) != 0)
#else
    if (!localtime_r(&now, &local))
#endif
        throw std::runtime_error("Cannot determine local date");
    char date[11]{};
    if (!std::strftime(date, sizeof date, "%Y-%m-%d", &local))
        throw std::runtime_error("Cannot format local date");
    return date;
}

std::string trim(const std::string& text) {
    constexpr auto space = " \t\n\r\f\v";
    auto first = text.find_first_not_of(space);
    if (first == std::string::npos) return {};
    return text.substr(first, text.find_last_not_of(space) - first + 1);
}

std::string defaultText(const agent::AgentLoopConfig& config, const SystemPromptOptions& options) {
    std::string tools;
    std::vector<std::string> rules;
    auto add = [&](const std::string& raw) {
        auto rule = trim(raw);
        if (!rule.empty() && std::find(rules.begin(), rules.end(), rule) == rules.end())
            rules.push_back(std::move(rule));
    };
    auto has = [&](const char* name) {
        return std::any_of(config.tools.begin(), config.tools.end(),
                           [&](const auto& tool) { return tool && tool->name() == name; });
    };
    if (has("bash") && !has("grep") && !has("find") && !has("ls"))
        add("Use bash for file operations like ls, rg, find");

    for (const auto& tool : config.tools) {
        if (!tool) throw std::invalid_argument("Missing tool in system prompt");
        const auto name = tool->name();
        std::string snippet;
        if (name == "read") {
            snippet = "Read file contents";
            add("Use read to examine files instead of cat or sed.");
        } else if (name == "write") {
            snippet = "Create or overwrite files";
            add("Use write only for new files or complete rewrites.");
        } else if (name == "edit") {
            snippet = "Make precise file edits with exact text replacement, including multiple disjoint "
                      "edits in one call";
            add("Use edit for precise changes (edits[].oldText must match exactly)");
            add("When changing multiple separate locations in one file, use one edit call with multiple "
                "entries in edits[] instead of multiple edit calls");
            add("Each edits[].oldText is matched against the original file, not after earlier edits are "
                "applied. Do not emit overlapping or nested edits. Merge nearby changes into one edit.");
            add("Keep edits[].oldText as small as possible while still being unique in the file. Do not "
                "pad with large unchanged regions.");
        } else if (name == "bash") {
            snippet = "Execute bash commands (ls, grep, find, etc.)";
        } else {
            const auto description = tool->description();
            snippet = trim(description.substr(0, description.find_first_of("\r\n")));
        }
        if (!snippet.empty()) tools += "- " + name + ": " + snippet + "\n";
    }
    for (const auto& rule : options.guidelines)
        add(rule);
    add("Be concise in your responses");
    add("Show file paths clearly when working with files");
    std::string prompt = "You are a coding assistant operating inside pi-cpp.\n\nAvailable tools:\n";
    prompt += tools.empty() ? "(none)\n" : tools;
    prompt += "\nGuidelines:";
    for (const auto& rule : rules)
        prompt += "\n- " + rule;
    return prompt;
}
} // namespace

std::string buildSystemPrompt(const fs::path& workspace, const agent::AgentLoopConfig& config,
                              const SystemPromptOptions& options) {
    if (workspace.empty()) throw std::invalid_argument("Workspace must not be empty");
    const auto root = fs::canonical(workspace);
    if (!fs::is_directory(root)) throw std::invalid_argument("Expected workspace directory");
    std::string text = config.systemPrompt && !config.systemPrompt->empty()
                           ? *config.systemPrompt
                           : defaultText(config, options);
    if (!options.append.empty()) text += "\n\n" + options.append;
    if (options.loadProjectInstructions) {
        Workspace files(root);
        for (const char* name : {"AGENTS.md", "AGENTS.MD"}) {
            auto content = files.readTextIfPresent(name, {});
            if (!content) continue;
            text += "\n\n<project_context>\n\nProject-specific instructions and guidelines:\n\n";
            text += "<project_instructions path=\"" + (root / name).generic_u8string() + "\">\n";
            text += *content + "\n</project_instructions>\n\n</project_context>\n";
            break;
        }
    }
    text += "\nCurrent date: " + localDate();
    text += "\nCurrent working directory: " + root.generic_u8string();
    return text;
}
} // namespace pi::coding_agent
