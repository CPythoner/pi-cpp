#include <pi/coding-agent/tools.hpp>

#include "workspace.hpp"

#include <algorithm>
#include <limits>
#include <string_view>

namespace pi::coding_agent {
namespace {
using Json = nlohmann::json;
using Error = agent::AgentToolError;
constexpr std::size_t maxLines = 2000;
constexpr std::size_t maxBytes = 50 * 1024;
constexpr int maxRange = std::numeric_limits<int>::max();

std::size_t positive(const Json& args, const char* key, std::size_t fallback) {
    const auto it = args.find(key);
    if (it == args.end()) return fallback;
    if (!it->is_number_integer() || it->get<std::uint64_t>() == 0 ||
        it->get<std::uint64_t>() > static_cast<std::uint64_t>(maxRange))
        throw Error(std::string(key) + " must be a positive 32-bit integer");
    return it->get<std::size_t>();
}

agent::AgentToolResult page(std::string_view input, std::size_t offset, std::size_t limit) {
    const std::size_t total = 1 + std::count(input.begin(), input.end(), '\n');
    if (offset > total)
        throw Error("Offset " + std::to_string(offset) + " is beyond end of file (" +
                    std::to_string(total) + " lines total)");

    for (std::size_t i = 1; i < offset; ++i) input.remove_prefix(input.find('\n') + 1);
    const auto selected = std::min(limit, total - offset + 1);
    const auto end = offset + selected - 1;
    // A trailing LF belongs to the previous line for truncation, but its
    // empty suffix remains addressable by offset (matching pi read.ts).
    std::size_t count = 0;
    std::string body;
    bool bytes = false;
    while (count < selected) {
        const auto line = input.substr(0, input.find('\n'));
        const bool finalEmpty = count + 1 == selected && line.empty() && count != 0;
        if (count == maxLines && !finalEmpty) break;
        if (body.size() + (count != 0 ? 1 : 0) + line.size() > maxBytes) {
            bytes = true;
            break;
        }
        if (count != 0) body += '\n';
        body += line;
        ++count;
        if (count < selected) input.remove_prefix(line.size() + 1);
    }

    const auto next = offset + count;
    const auto last = next - 1;
    Json details = {{"startLine",offset},{"totalLines",total},{"outputLines",count}};
    if (!count) {
        details["firstLineExceedsLimit"] = true;
        body = "[Line " + std::to_string(offset) + " exceeds 50.0KB limit.]";
    } else if (last < total) {
        details["nextOffset"] = next;
        if (last < end) {
            details["truncatedBy"] = bytes ? "bytes" : "lines";
            body += "\n\n[Showing lines " + std::to_string(offset) + "-" + std::to_string(last) +
                    " of " + std::to_string(total) + (bytes ? " (50.0KB limit)" : "");
        } else {
            body += "\n\n[" + std::to_string(total - last) + " more lines in file";
        }
        body += ". Use offset=" + std::to_string(next) + " to continue.]";
    }
    return {{ai::TextContent{std::move(body), {}}}, std::move(details), false};
}

class ReadTool final : public agent::AgentTool {
public:
    explicit ReadTool(const std::filesystem::path& root) : workspace_(root) {}
    std::string name() const override { return "read"; }
    std::string label() const override { return "Read"; }
    std::string description() const override {
        return "Read a workspace UTF-8 file up to 1 MiB. Returns up to 2000 lines or 50 KiB. "
               "Use 1-based offset and optional line limit to page through text.";
    }
    Json parameters() const override {
        const Json range = {{"type","integer"},{"minimum",1},{"maximum",maxRange}};
        return {{"type","object"}, {"required",{"path"}}, {"additionalProperties",false},
                {"properties", {{"path",{{"type","string"},{"minLength",1}}},
                                {"offset",range},{"limit",range}}}};
    }

    agent::AgentToolResult execute(const agent::AgentToolCallContext& call,
        const ai::CancellationToken& signal, const agent::AgentToolUpdateCallback&) override {
        const auto& args = call.args;
        if (!args.contains("path") || !args.at("path").is_string()) throw Error("Expected a file path");
        const auto offset = positive(args, "offset", 1);
        const auto limit = positive(args, "limit", maxRange);
        return page(workspace_.readText(args.at("path").get_ref<const std::string&>(), signal),
                    offset, limit);
    }
private:
    Workspace workspace_;
};
} // namespace

std::shared_ptr<agent::AgentTool> createReadTool(const std::filesystem::path& workspace) {
    return std::make_shared<ReadTool>(workspace);
}
} // namespace pi::coding_agent
