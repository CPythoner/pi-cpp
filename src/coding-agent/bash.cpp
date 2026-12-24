#include "bash_process.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace pi::coding_agent {
namespace {
using Json = nlohmann::json;
using Error = agent::AgentToolError;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr std::size_t maxBytes = 50 * 1024;
constexpr std::size_t maxLines = 2000;

std::string safeText(const std::string& raw) {
    // Invalid UTF-8 and embedded NUL must not break JSON or truncate what().
    auto text =
        Json::parse(Json(raw).dump(-1, ' ', false, Json::error_handler_t::replace)).get<std::string>();
    std::replace(text.begin(), text.end(), '\0', '?');
    return text;
}

struct Tail {
    std::string buffer;
    std::uint64_t bytes = 0, lines = 0;
    void append(std::string_view chunk) {
        lines += std::count(chunk.begin(), chunk.end(), '\n');
        bytes += chunk.size();
        buffer += chunk;
        if (buffer.size() > 3 * maxBytes) buffer.erase(0, buffer.size() - 2 * maxBytes);
    }
    agent::AgentToolResult snapshot(bool final) const {
        std::string out = safeText(buffer);
        Json details = Json::object();
        const auto total = lines + (!out.empty() && out.back() != '\n' ? 1 : 0);
        if (bytes > maxBytes || total > maxLines || out.size() > maxBytes) {
            if (!out.empty() && out.back() == '\n') out.pop_back();
            std::size_t first = out.size();
            std::size_t count = 0;
            bool partial = false;
            while (count < maxLines) {
                const auto start = first == 0 ? 0 : out.rfind('\n', first - 1) + 1;
                if (out.size() - start > maxBytes) {
                    if (!count) {
                        first = out.size() - maxBytes;
                        while ((static_cast<unsigned char>(out[first]) & 0xc0) == 0x80)
                            ++first;
                        partial = true;
                        ++count;
                    } else
                        ++first;
                    break;
                }
                ++count;
                if (start == 0) {
                    first = 0;
                    break;
                }
                first = start - 1;
                if (count == maxLines) {
                    ++first;
                    break;
                }
            }
            out.erase(0, first);
            details["truncation"] = {
                {"truncated", true},          {"truncatedBy", count == maxLines ? "lines" : "bytes"},
                {"totalBytes", bytes},        {"totalLines", total},
                {"outputBytes", out.size()},  {"outputLines", count},
                {"lastLinePartial", partial}, {"maxBytes", maxBytes},
                {"maxLines", maxLines}};
            if (final)
                out += "\n\n[Output truncated: showing the last " + std::to_string(out.size()) +
                       " bytes of " + std::to_string(bytes) + ".]";
        }
        return {{ai::TextContent{std::move(out), {}}}, std::move(details), false};
    }
};

class BashTool final : public agent::AgentTool {
    const detail::BashProcess process_;
    const ApproveBash approve_;
    const std::chrono::milliseconds limit_;

public:
    BashTool(const std::filesystem::path& workspace, ApproveBash approve, const BashOptions& options)
        : process_(workspace, options.shellPath), approve_(std::move(approve)),
          limit_(options.maxTimeout) {}
    std::string name() const override { return "bash"; }
    std::string label() const override { return "Bash"; }
    std::string description() const override {
        return "Run an approved Bash command in the workspace. Timeout is in seconds. "
               "Returns the last 2000 lines or 50 KiB of merged stdout and stderr.";
    }
    agent::ToolExecutionMode executionMode() const override {
        return agent::ToolExecutionMode::Sequential;
    }
    Json parameters() const override {
        return {{"type", "object"},
                {"required", {"command"}},
                {"additionalProperties", false},
                {"properties",
                 {{"command", {{"type", "string"}, {"minLength", 1}}},
                  {"timeout",
                   {{"type", "number"},
                    {"minimum", 0.001},
                    {"maximum", static_cast<double>(limit_.count()) / 1000.0}}}}}};
    }
    agent::AgentToolResult execute(const agent::AgentToolCallContext& call,
                                   const ai::CancellationToken& signal,
                                   const agent::AgentToolUpdateCallback& update) override {
        if (signal.requested()) throw Error("Command aborted");
        const auto& args = call.args;
        if (call.toolName != "bash" || call.toolCallId.empty() || !args.contains("command") ||
            !args.at("command").is_string() || args.size() != (args.contains("timeout") ? 2u : 1u))
            throw Error("Invalid Bash invocation");
        const auto command = args.at("command").get<std::string>();
        if (command.empty() || command.size() > 8192 || command.find('\0') != std::string::npos ||
            safeText(command) != command)
            throw Error("Expected a UTF-8 command of 1 to 8192 bytes without NUL");
        auto timeout = limit_;
        if (args.contains("timeout")) {
            const auto& value = args.at("timeout");
            if (!value.is_number()) throw Error("Invalid timeout");
            const double seconds = value.get<double>();
            if (!std::isfinite(seconds) || seconds < 0.001 ||
                seconds > static_cast<double>(limit_.count()) / 1000.0)
                throw Error("Timeout outside host limits");
            timeout = std::chrono::milliseconds(static_cast<long long>(std::ceil(seconds * 1000.0)));
        }
        const BashRequest request{call, process_.workspace, process_.executable, timeout,
                                  "Runs as the current user. Can read or modify files outside the "
                                  "workspace and access the network. "
                                  "Output is returned to the model."};
        if (!approve_(request, signal)) throw Error("Command not approved");
        if (signal.requested()) throw Error("Command aborted");
        if (update) update({});
        const auto deadline = Clock::now() + timeout;
        Tail tail;
        auto nextUpdate = Clock::time_point::min();
        bool dirty = false;
        auto fail = [&](const std::string& reason) {
            const auto result = tail.snapshot(true);
            const auto& out = std::get<ai::TextContent>(result.content.front()).text;
            throw Error((out.empty() ? "" : out + "\n\n") + reason);
        };
        auto check = [&]() {
            if (signal.requested()) fail("Command aborted");
            if (Clock::now() >= deadline) {
                const auto seconds = timeout.count() % 1000 == 0
                                         ? std::to_string(timeout.count() / 1000)
                                         : Json(static_cast<double>(timeout.count()) / 1000.0).dump();
                fail("Command timed out after " + seconds + " seconds");
            }
        };
        check();
        const int code = process_.run(command, [&](std::string_view chunk) {
            check();
            if (!chunk.empty()) {
                tail.append(chunk);
                dirty = true;
            }
            if (update && dirty && Clock::now() >= nextUpdate) {
                update(tail.snapshot(false));
                dirty = false;
                nextUpdate = Clock::now() + 100ms;
                check();
            }
        });
        if (dirty && update) update(tail.snapshot(false));
        if (signal.requested()) fail("Command aborted");
        auto result = tail.snapshot(true);
        auto& out = std::get<ai::TextContent>(result.content.front()).text;
        if (out.empty()) out = "(no output)";
        if (code != 0) throw Error(out + "\n\nCommand exited with code " + std::to_string(code));
        return result;
    }
};
} // namespace
std::shared_ptr<agent::AgentTool> createBashTool(const std::filesystem::path& workspace,
                                                 ApproveBash approve, BashOptions options) {
    if (!approve || workspace.empty() ||
        (!options.shellPath.empty() && !options.shellPath.is_absolute()) || options.maxTimeout < 1ms ||
        options.maxTimeout > 24h)
        throw std::invalid_argument(
            "Bash requires a workspace, an approver, an absolute shell and a 1 ms to 24 h limit");
    return std::make_shared<BashTool>(workspace, std::move(approve), options);
}
} // namespace pi::coding_agent
