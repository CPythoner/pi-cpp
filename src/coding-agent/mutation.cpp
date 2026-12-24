#include <pi/coding-agent/tools.hpp>
#include "workspace.hpp"

#include <algorithm>
#include <utility>
#include <string_view>

namespace pi::coding_agent {
namespace {
using Json = nlohmann::json;
using Error = agent::AgentToolError;
constexpr std::size_t maxBytes = 1024 * 1024;
constexpr std::size_t maxDiff = 65536;

const std::string& stringArg(const Json& args, const char* field) {
    if (!args.contains(field) || !args.at(field).is_string())
        throw Error(std::string("Expected a string for ") + field);
    const auto& text = args.at(field).get_ref<const std::string&>();
    if (text.size() > maxBytes || text.find('\0') != std::string::npos)
        throw Error("Expected text up to 1 MiB");
    return text;
}

std::string normalize(std::string_view text) {
    std::string result;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\r') {
            if (i + 1 < text.size() && text[i + 1] == '\n') ++i;
            result += '\n';
        } else
            result += text[i];
    }
    return result;
}

std::string applyEdits(const std::string& bytes, const Json& edits, const std::string& path) {
    const auto lf = bytes.find('\n');
    const bool crlf = lf != std::string::npos && lf && bytes[lf - 1] == '\r';
    const std::size_t bom = bytes.compare(0, 3, "\xef\xbb\xbf") == 0 ? 3 : 0;
    const auto original = normalize(std::string_view(bytes).substr(bom));
    struct Replacement {
        std::size_t start, end;
        std::string value;
    };
    std::vector<Replacement> changes;
    std::size_t total = 0;
    for (const auto& pair : edits) {
        if (!pair.is_object() || pair.size() != 2) throw Error("Expected oldText and newText");
        const auto from = normalize(stringArg(pair, "oldText"));
        const auto to = normalize(stringArg(pair, "newText"));
        const auto label = "edits[" + std::to_string(changes.size()) + "] in " + path;
        if (from.empty()) throw Error("Empty oldText for " + label);
        const auto at = original.find(from);
        if (at == std::string::npos)
            throw Error("No exact match for " + label + ". Check whitespace and newlines.");
        if (original.find(from, at + 1) != std::string::npos)
            throw Error("Multiple matches for " + label + ". Include more context.");
        total += to.size();
        if (total > maxBytes) throw Error("Replacement exceeds 1 MiB");
        changes.push_back({at, at + from.size(), to});
    }
    std::sort(changes.begin(), changes.end(),
              [](const auto& a, const auto& b) { return a.start < b.start; });
    std::string updated;
    std::size_t pos = 0;
    for (const auto& change : changes) {
        if (pos > change.start) throw Error("Overlapping edits in " + path);
        updated.append(original, pos, change.start - pos);
        updated += change.value;
        pos = change.end;
    }
    updated.append(original, pos);
    if (updated == original) throw Error("No changes made to " + path);
    std::string result = bytes.substr(0, bom);
    for (char c : updated) {
        if (crlf && c == '\n') result += '\r';
        result += c;
    }
    return result;
}

// Keep one contiguous hunk including all intervening text. Never elide
// changed bytes or pass unescaped terminal control sequences to the host.
void preview(FileChange& change, std::string_view before, std::string_view after) {
    std::size_t line = 1;
    while (!before.empty() && !after.empty()) {
        const auto n = before.find('\n');
        if (n == std::string_view::npos || before.substr(0, n + 1) != after.substr(0, n + 1)) break;
        before.remove_prefix(n + 1);
        after.remove_prefix(n + 1);
        ++line;
    }
    change.firstChangedLine = line;
    const auto lastLine = [](std::string_view text) {
        if (text.size() < 2) return std::size_t{0};
        return text.rfind('\n', text.size() - 2) + 1;
    };
    while (!before.empty() && !after.empty()) {
        const auto a = lastLine(before), b = lastLine(after);
        if (before.substr(a) != after.substr(b)) break;
        before = before.substr(0, a);
        after = after.substr(0, b);
    }
    const auto path = Json(change.path).dump();
    change.diff = "--- " + (change.creating ? "/dev/null" : path) + "\n+++ " + path + "\n@@ line " +
                  std::to_string(line) + " @@\n";
    auto append = [&](char mark, std::string_view block) {
        while (!block.empty()) {
            auto n = block.find('\n');
            const auto escaped = Json(std::string(block.substr(0, n))).dump();
            change.diff += mark;
            change.diff.append(escaped, 1, escaped.size() - 2);
            change.diff += '\n';
            if (n == std::string_view::npos) {
                change.diff += "\\ No newline at end of file\n";
                break;
            }
            if (change.diff.size() > maxDiff) throw Error("Diff exceeds 64 KiB");
            block.remove_prefix(n + 1);
        }
    };
    append('-', before);
    append('+', after);
    if (change.diff.size() > maxDiff) throw Error("Diff exceeds 64 KiB");
}

class MutationTool final : public agent::AgentTool {
    Workspace workspace_;
    ApproveFileChange approve_;
    bool edit_;

public:
    MutationTool(const std::filesystem::path& root, ApproveFileChange approve, bool edit)
        : workspace_(root), approve_(std::move(approve)), edit_(edit) {
        if (!approve_) throw std::invalid_argument("File mutations require an approver");
    }
    std::string name() const override { return edit_ ? "edit" : "write"; }
    std::string label() const override { return name(); }
    std::string description() const override {
        return edit_ ? "Replace unique non-overlapping oldText matches in the same original UTF-8 file."
                     : "Create or overwrite a workspace UTF-8 file, creating missing parent directories.";
    }
    Json parameters() const override {
        const Json str = {{"type", "string"}};
        const Json pair = {
            {"type", "object"},
            {"required", {"oldText", "newText"}},
            {"additionalProperties", false},
            {"properties", {{"oldText", {{"type", "string"}, {"minLength", 1}}}, {"newText", str}}}};
        const Json batch = {{"type", "array"}, {"minItems", 1}, {"maxItems", 256}, {"items", pair}};
        const auto field = edit_ ? "edits" : "content";
        return {{"type", "object"},
                {"additionalProperties", false},
                {"required", {"path", field}},
                {"properties",
                 {{"path", {{"type", "string"}, {"minLength", 1}}}, {field, edit_ ? batch : str}}}};
    }
    Json prepareArguments(const Json& raw) const override {
        if (!edit_ || !raw.is_object()) return raw;
        Json args = raw;
        if (args.contains("edits") && args["edits"].is_string()) {
            auto parsed = Json::parse(args["edits"].get_ref<const std::string&>(), nullptr, false);
            if (parsed.is_array()) args["edits"] = std::move(parsed);
        }
        if (args.contains("oldText") && args.contains("newText")) {
            if (!args.contains("edits")) args["edits"] = Json::array();
            if (!args["edits"].is_array()) throw Error("Invalid edits");
            args["edits"].push_back({{"oldText", args.at("oldText")}, {"newText", args.at("newText")}});
            args.erase("oldText");
            args.erase("newText");
        }
        return args;
    }
    agent::AgentToolResult execute(const agent::AgentToolCallContext& context,
                                   const ai::CancellationToken& signal,
                                   const agent::AgentToolUpdateCallback&) override {
        if (context.toolName != name() || context.toolCallId.empty())
            throw Error("Invalid tool call identity");
        auto args = prepareArguments(context.args);
        const auto& path = stringArg(args, "path");
        if (args.size() != 2 || (edit_ && (!args.contains("edits") || !args.at("edits").is_array() ||
                                           args.at("edits").empty() || args.at("edits").size() > 256)))
            throw Error("Invalid file mutation arguments");
        FileChange change{{context.toolCallId, name(), args}, path, false, {}, 0};
        std::size_t bytes = 0;
        workspace_.mutate(path, signal, [&](const std::optional<std::string>& prior) {
            if (edit_ && !prior) throw Error("Could not edit missing file: " + path);
            change.creating = !prior;
            auto next = edit_ ? applyEdits(*prior, args.at("edits"), path) : stringArg(args, "content");
            if (next.size() > maxBytes) throw Error("File exceeds 1 MiB");
            bytes = next.size();
            preview(change, prior ? std::string_view(*prior) : std::string_view{}, next);
            if (signal.requested() || !approve_(change, signal)) throw Error("File change not approved");
            return next;
        });
        const auto msg = edit_ ? "Successfully replaced " + std::to_string(args.at("edits").size()) +
                                     " block(s) in " + path + "."
                               : "Successfully wrote " + std::to_string(bytes) + " bytes to " + path;
        Json details = {
            {"diff", change.diff}, {"firstChangedLine", change.firstChangedLine}, {"bytes", bytes}};
        return {{ai::TextContent{msg, {}}}, std::move(details), false};
    }
};
} // namespace
std::shared_ptr<agent::AgentTool> createWriteTool(const std::filesystem::path& workspace,
                                                  ApproveFileChange approve) {
    return std::make_shared<MutationTool>(workspace, std::move(approve), false);
}
std::shared_ptr<agent::AgentTool> createEditTool(const std::filesystem::path& workspace,
                                                 ApproveFileChange approve) {
    return std::make_shared<MutationTool>(workspace, std::move(approve), true);
}
} // namespace pi::coding_agent
