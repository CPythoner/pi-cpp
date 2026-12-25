#include <pi/coding-agent/tools.hpp>
#include <pi/coding-agent/coding_agent.hpp>
#include <doctest/doctest.h>

#include <chrono>
#include <fstream>
#include <future>
#include <thread>
#include <variant>

namespace {
using namespace pi;
using namespace pi::coding_agent;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
using Json = nlohmann::json;
using Tool = std::shared_ptr<agent::AgentTool>;
using Error = agent::AgentToolError;

BashOptions options() {
    BashOptions result;
#ifdef PI_TEST_BASH
    result.shellPath = fs::u8path(PI_TEST_BASH);
#endif
    return result;
}
bool allow(const BashRequest&, const ai::CancellationToken&) { return true; }
struct Fixture {
    fs::path root =
        fs::temp_directory_path() /
        ("pi bash " + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    Fixture() {
        if (!fs::create_directory(root)) throw std::runtime_error("temp directory exists");
    }
    ~Fixture() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
    Tool tool(ApproveBash approve = allow) const { return createBashTool(root, approve, options()); }
};
agent::AgentToolResult run(const Tool& tool, Json args, const ai::CancellationToken& signal = {},
                           const agent::AgentToolUpdateCallback& update = {}) {
    return tool->execute({"bash-1", "bash", std::move(args)}, signal, update);
}
std::string text(const agent::AgentToolResult& result) {
    return std::get<ai::TextContent>(result.content.at(0)).text;
}
Json cmd(std::string command) { return {{"command", std::move(command)}}; }

TEST_CASE("bash requires explicit per-call approval with full context") {
    Fixture f;
    CHECK_THROWS(f.tool({}));
    int calls = 0;
    const std::string command = "printf unsafe > marker";
    auto tool = f.tool([&](const BashRequest& request, const auto&) {
        ++calls;
        CHECK(request.call.toolCallId == "bash-1");
        CHECK(request.call.args.at("command") == command);
        CHECK(request.workspace == fs::canonical(f.root));
        CHECK(request.shellPath.is_absolute());
        CHECK(request.timeout == 10s);
        CHECK_FALSE(request.warning.empty());
        return false;
    });
    CHECK(tool->executionMode() == agent::ToolExecutionMode::Sequential);
    for (int i = 0; i < 2; ++i)
        CHECK_THROWS_AS(run(tool, cmd(command)), Error);
    CHECK(calls == 2);
    CHECK_FALSE(fs::exists(f.root / "marker"));
    auto cancelled =
        f.tool([&](const auto&, const auto&) -> bool { throw std::runtime_error("closed"); });
    CHECK_THROWS(run(cancelled, cmd(command)));
    ai::CancellationToken token;
    auto stop = f.tool([&](const auto&, const auto&) {
        token.request();
        return true;
    });
    CHECK_THROWS_AS(run(stop, cmd(command), token), Error);
    CHECK_THROWS_AS(run(tool, cmd(command), token), Error);
    for (auto args : std::vector<Json>{cmd(""),
                                       cmd(std::string("x\0y", 3)),
                                       {{"command", command}, {"cwd", ".."}},
                                       {{"command", command}, {"timeout", 0}},
                                       {{"command", command}, {"timeout", -1}},
                                       {{"command", command}, {"timeout", 11}},
                                       {{"command", command}, {"timeout", "1"}}})
        CHECK_THROWS_AS(run(tool, args), Error);
    CHECK(calls == 2);
    CHECK_FALSE(fs::exists(f.root / "marker"));
}

TEST_CASE("shell output, stdin, environment, working directory and exit status") {
    Fixture f;
    auto tool = f.tool();
    std::ofstream(f.root / "file name") << "good";
    CHECK(text(run(tool, cmd("cat 'file name'"))) == "good");
    CHECK(text(run(tool, cmd(":"))) == "(no output)");
#ifndef _WIN32
    // Signal 0 verifies that the shell's PID also names its own process group.
    CHECK(text(run(tool, cmd("kill -0 -- -$$ && printf grouped"))) == "grouped");
#endif
    CHECK(text(run(tool, cmd("printf 'a'; printf 'b' >&2"))) == "ab");
    CHECK(text(run(tool, cmd("printf '%s' '\"a b\" \\test 中文'"))) == "\"a b\" \\test 中文");
    CHECK(text(run(tool, cmd("if read line; then echo open; else printf eof; fi"))) == "eof");
    CHECK(text(run(tool, cmd("printf '%s' \"${PI_TEST_PRIVATE_VALUE:-absent}\""))) == "absent");
    CHECK_THROWS_WITH(run(tool, cmd("printf err >&2; exit 7")), "err\n\nCommand exited with code 7");
    CHECK_THROWS_WITH(run(tool, cmd("exit 9")), "(no output)\n\nCommand exited with code 9");
    auto binary = run(tool, cmd("printf '\\377\\000end'"));
    CHECK_NOTHROW(Json(binary).dump());
    CHECK(text(binary).find("end") != std::string::npos);
}

TEST_CASE("progress is bounded and oversized output keeps the tail") {
    Fixture f;
    auto tool = f.tool();
    std::vector<std::string> updates;
    auto output = run(tool, cmd("printf begin; sleep 0.2; printf done"), {}, [&](const auto& value) {
        if (!value.content.empty()) updates.push_back(text(value));
    });
    CHECK(text(output) == "begindone");
    REQUIRE(updates.size() >= 2);
    CHECK(updates.front() == "begin");
    CHECK(updates.back() == "begindone");
    const auto lines = run(tool, cmd("for ((i=1;i<=2002;++i)); do echo $i; done"));
    CHECK(lines.details.at("truncation").at("truncatedBy") == "lines");
    CHECK(text(lines).find("3\n4\n5\n") == 0);
    CHECK(text(lines).find("2002") != std::string::npos);
    auto wide = run(tool, cmd("printf '%070000d' 0; printf '尾'"));
    const auto& meta = wide.details.at("truncation");
    CHECK(meta.at("truncatedBy") == "bytes");
    CHECK(meta.at("outputBytes") == 51200);
    CHECK(text(wide).find("尾") != std::string::npos);
    CHECK_NOTHROW(Json(wide).dump());
    CHECK(fs::is_empty(f.root));
}

TEST_CASE("timeout, cancellation, callback failure and normal exit clean up descendants") {
    Fixture f;
    auto tool = f.tool();
    const std::string background = "(sleep 1.2; printf leaked > leaked) & ";
    SUBCASE("timeout") {
        const auto start = std::chrono::steady_clock::now();
        CHECK_THROWS_AS(run(tool, {{"command", background + "wait"}, {"timeout", 0.4}}), Error);
        CHECK(std::chrono::steady_clock::now() - start < 3s);
    }
    SUBCASE("cancel after output") {
        ai::CancellationToken signal;
        bool seen = false;
        CHECK_THROWS_AS(run(tool, cmd(background + "printf ready; wait"), signal,
                            [&](const auto& r) {
                                if (!r.content.empty()) {
                                    seen = true;
                                    signal.request();
                                }
                            }),
                        Error);
        CHECK(seen);
    }
    SUBCASE("callback throws") {
        CHECK_THROWS_WITH(run(tool, cmd(background + "printf ready; wait"), {},
                              [](const auto& r) {
                                  if (!r.content.empty()) throw std::runtime_error("handler");
                              }),
                          "handler");
    }
    SUBCASE("background stdout inherited") {
        CHECK(text(run(tool, cmd(background + "printf done"))) == "done");
    }
    std::this_thread::sleep_for(1400ms);
    CHECK_FALSE(fs::exists(f.root / "leaked"));
    CHECK(text(run(tool, cmd("printf recovered"))) == "recovered");
}

TEST_CASE("independent read edit bash workflow") {
    Fixture f;
    std::ofstream(f.root / "message.txt") << "old";
    const auto read = createReadTool(f.root);
    const auto edit = createEditTool(f.root, [](const auto&, const auto&) { return true; });
    auto original = read->execute({"one", "read", {{"path", "message.txt"}}}, {}, {});
    edit->execute(
        {"two", "edit", {{"path", "message.txt"}, {"oldText", text(original)}, {"newText", "new"}}}, {},
        {});
    CHECK(text(run(f.tool(), cmd("test \"$(cat message.txt)\" = new && printf verified"))) == "verified");
}

TEST_CASE("host deadline and cancellation work without output") {
    Fixture f;
    auto opts = options();
    opts.maxTimeout = 500ms;
    auto tool = createBashTool(f.root, allow, opts);
    CHECK_THROWS_WITH(run(tool, cmd("sleep 4")), "Command timed out after 0.5 seconds");
    CHECK_THROWS_AS(run(tool, {{"command", "printf unwanted"}, {"timeout", 1}}), Error);
    ai::CancellationToken token;
    auto done = std::async(std::launch::async, [&] { return run(f.tool(), cmd("sleep 5"), token); });
    std::this_thread::sleep_for(150ms);
    token.request();
    CHECK(done.wait_for(2s) == std::future_status::ready);
    CHECK_THROWS_WITH((void)done.get(), "Command aborted");
}

TEST_CASE("Agent validates and gates Bash, returning errors with the same call id") {
    Fixture f;
    bool invalid = false, blocked = false, denied = false;
    SUBCASE("invalid") { invalid = true; }
    SUBCASE("host beforeToolCall") { blocked = true; }
    SUBCASE("command approval") { denied = true; }
    SUBCASE("approved") {}
    int approvals = 0, before = 0, after = 0, turn = 0;
    agent::AgentLoopConfig cfg;
    cfg.model.api = "openai-completions";
    cfg.model.provider = "consumer";
    cfg.model.id = "scripted";
    cfg.tools = {f.tool([&](const auto&, const auto&) {
        ++approvals;
        return !denied;
    })};
    cfg.beforeToolCall = [&](const auto&, const auto&) {
        ++before;
        return agent::BeforeToolCallDecision{blocked, "blocked"};
    };
    cfg.afterToolCall = [&](const auto&, const auto&) {
        ++after;
        return std::optional<agent::AfterToolCallOverride>{};
    };
    cfg.streamFn = [&](const auto&, const auto&, const auto&) {
        auto stream = ai::createAssistantMessageEventStream();
        ai::AssistantMessage msg;
        stream.push(ai::EvStart{msg});
        if (++turn == 1) {
            ai::ToolCall call;
            call.id = "same-id";
            call.name = "bash";
            call.arguments = cmd("printf done > verified");
            if (invalid) call.arguments["timeout"] = -1;
            msg.content = {call};
            msg.stopReason = ai::StopReason::ToolUse;
        } else {
            msg.content = {ai::TextContent{"done", {}}};
            msg.stopReason = ai::StopReason::Stop;
        }
        stream.push(ai::EvDone{msg.stopReason, msg});
        return stream;
    };
    CodingAgent app(f.root, cfg);
    app.agent().prompt("verify").get();
    auto state = app.agent().state();
    REQUIRE(state.messages.size() == 4);
    const auto& result = std::get<ai::ToolResultMessage>(state.messages.at(2));
    CHECK(result.toolCallId == "same-id");
    const bool failed = invalid || blocked || denied;
    CHECK(result.isError == failed);
    CHECK(before == (invalid ? 0 : 1));
    CHECK(approvals == ((invalid || blocked) ? 0 : 1));
    CHECK(after == approvals);
    CHECK(fs::exists(f.root / "verified") == !failed);
}

#ifndef _WIN32
TEST_CASE("workspace replaced during approval cannot redirect Bash") {
    Fixture f;
    fs::create_directory(f.root / "work");
    auto tool = createBashTool(f.root / "work", [&](const auto&, const auto&) {
        fs::rename(f.root / "work", f.root / "renamed");
        fs::create_directory(f.root / "work");
        return true;
    });
    CHECK_THROWS_AS(run(tool, cmd("touch marker")), Error);
    CHECK_FALSE(fs::exists(f.root / "work/marker"));
    CHECK_FALSE(fs::exists(f.root / "renamed/marker"));
}
#endif
} // namespace
