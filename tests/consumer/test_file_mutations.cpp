#include <pi/coding-agent/tools.hpp>
#include <pi/coding-agent/coding_agent.hpp>
#include <doctest/doctest.h>

#include <chrono>
#include <variant>
#include <fstream>
#include <future>
#include <iterator>

namespace {
using namespace pi;
using namespace pi::coding_agent;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
using Json = nlohmann::json;
using Tool = std::shared_ptr<agent::AgentTool>;
using Error = agent::AgentToolError;

struct Fixture {
    fs::path root =
        fs::temp_directory_path() /
        ("pi-mutation-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    Fixture() {
        if (!fs::create_directory(root)) throw std::runtime_error("temp directory exists");
    }
    ~Fixture() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
    void put(const std::string& name, const std::string& text) {
        std::ofstream out(root / name, std::ios::binary);
        out.exceptions(std::ios::failbit | std::ios::badbit);
        out << text;
    }
    std::string get(const std::string& name) {
        std::ifstream in(root / name, std::ios::binary);
        if (!in) throw std::runtime_error("unreadable fixture");
        return {std::istreambuf_iterator<char>(in), {}};
    }
};
bool yes(const FileChange&, const ai::CancellationToken&) { return true; }
agent::AgentToolResult run(const Tool& tool, Json args, const ai::CancellationToken& token = {}) {
    return tool->execute({"call-1", tool->name(), std::move(args)}, token, {});
}
Json writeArgs(std::string path, std::string text) { return {{"path", path}, {"content", text}}; }
Json editArgs(std::string path, std::string from, std::string to) {
    return {{"path", path}, {"oldText", from}, {"newText", to}};
}

TEST_CASE("write creates parents only after explicit approval and preserves ordinary permissions") {
    Fixture f;
    CHECK_THROWS(createWriteTool(f.root, {}));
    CHECK_THROWS(createEditTool(f.root, {}));
    auto args = writeArgs("a/b/file", "first\n");
    int calls = 0;
    auto write = createWriteTool(f.root, [&](const FileChange& c, const ai::CancellationToken&) {
        ++calls;
        CHECK(c.call.toolCallId == "call-1");
        CHECK(c.call.toolName == "write");
        CHECK(c.call.args == args);
        CHECK(c.path == "a/b/file");
        CHECK(c.creating);
        CHECK(c.diff.find("+first") != std::string::npos);
        CHECK_FALSE(fs::exists(f.root / "a"));
        return calls == 2;
    });
    CHECK_THROWS_AS(run(write, args), Error);
    CHECK_FALSE(fs::exists(f.root / "a"));
    run(write, args);
    CHECK(calls == 2);
    CHECK(f.get("a/b/file") == "first\n");
#ifndef _WIN32
    fs::permissions(f.root / "a/b/file", fs::perms::owner_all);
#endif
    run(createWriteTool(f.root, yes), writeArgs("a/b/file", "second"));
    CHECK(f.get("a/b/file") == "second");
#ifndef _WIN32
    CHECK(fs::status(f.root / "a/b/file").permissions() == fs::perms::owner_all);
#endif
}

TEST_CASE("edit batches refer to the original text and preserve BOM and CRLF") {
    Fixture f;
    const std::string bom = "\xef\xbb\xbf";
    f.put("f", bom + "a\r\nb\r\n");
    std::string approved;
    auto edit = createEditTool(f.root, [&](const FileChange& c, const ai::CancellationToken&) {
        CHECK_FALSE(c.creating);
        approved = c.diff;
        return true;
    });
    auto changes =
        Json::array({{{"oldText", "b"}, {"newText", "one\ntwo"}}, {{"oldText", "a"}, {"newText", "b"}}});
    const auto result = run(edit, {{"path", "f"}, {"edits", changes}});
    CHECK(f.get("f") == bom + "b\r\none\r\ntwo\r\n");
    CHECK(result.details.at("diff") == approved);
    CHECK(result.details.at("firstChangedLine") == 1);
    CHECK(approved.find("+one\\r") != std::string::npos);
    run(edit, editArgs("f", "one\ntwo", "three"));
    CHECK(f.get("f") == bom + "b\r\nthree\r\n");
}

TEST_CASE("bad edits and unsafe paths never reach approval") {
    Fixture f;
    f.put("f", "abc abcdef");
    int calls = 0;
    auto approve = [&](const FileChange&, const ai::CancellationToken&) {
        ++calls;
        return true;
    };
    auto edit = createEditTool(f.root, approve);
    auto write = createWriteTool(f.root, approve);
    for (const auto& before : {"", "missing", "abc", "def"}) {
        CHECK_THROWS_AS(run(edit, editArgs("f", before, "def")), Error);
    }
    auto overlap =
        Json::array({{{"oldText", "abcde"}, {"newText", "1"}}, {{"oldText", "def"}, {"newText", "2"}}});
    CHECK_THROWS_AS(run(edit, {{"path", "f"}, {"edits", overlap}}), Error);
    CHECK_THROWS_AS(run(edit, editArgs("absent", "a", "b")), Error);
    for (const auto& name : {"../x", "/x", "a/../x", ".git/config", ".pi-cpp/tmp", "f:stream", "f/."})
        CHECK_THROWS_AS(run(write, writeArgs(name, "x")), Error);
    CHECK_THROWS_AS(run(write, writeArgs("f", std::string("a\0b", 3))), Error);
    CHECK_THROWS_AS(run(write, writeArgs("f", std::string(1024 * 1024 + 1, 'a'))), Error);
    CHECK_THROWS_AS(run(write, writeArgs("f", std::string(70000, 'a'))), Error);
    fs::create_hard_link(f.root / "f", f.root / "hard");
    CHECK_THROWS_AS(run(write, writeArgs("hard", "x")), Error);
#ifndef _WIN32
    fs::create_symlink(f.root / "f", f.root / "sym");
    fs::create_directory_symlink(f.root, f.root / "dir");
    CHECK_THROWS_AS(run(write, writeArgs("sym", "x")), Error);
    CHECK_THROWS_AS(run(write, writeArgs("dir/new", "x")), Error);
#endif
    CHECK(calls == 0);
    CHECK(f.get("f") == "abc abcdef");
}

TEST_CASE("stale approvals never overwrite another file or leave temporary files") {
    Fixture f;
    f.put("f", "old");
    SUBCASE("external content change") {
        auto edit = createEditTool(f.root, [&](const auto&, const auto&) {
            f.put("f", "outside");
            return true;
        });
        CHECK_THROWS_AS(run(edit, editArgs("f", "old", "edited")), Error);
        CHECK(f.get("f") == "outside");
    }
    SUBCASE("different file with identical bytes") {
        auto write = createWriteTool(f.root, [&](const auto&, const auto&) {
            fs::rename(f.root / "f", f.root / "other");
            f.put("f", "old");
            return true;
        });
        CHECK_THROWS_AS(run(write, writeArgs("f", "changed")), Error);
        CHECK(f.get("f") == "old");
        fs::remove(f.root / "other");
    }
    SUBCASE("creation race") {
        auto write = createWriteTool(f.root, [&](const auto&, const auto&) {
            f.put("new", "external");
            return true;
        });
        CHECK_THROWS_AS(run(write, writeArgs("new", "ours")), Error);
        CHECK(f.get("new") == "external");
        fs::remove(f.root / "new");
    }
    SUBCASE("approval exception and cancellation") {
        ai::CancellationToken token;
        auto write = createWriteTool(f.root, [&](const auto&, const auto&) {
            token.request();
            return true;
        });
        CHECK_THROWS_AS(run(write, writeArgs("a/b/file", "ours"), token), Error);
        auto bad = createEditTool(
            f.root, [](const auto&, const auto&) -> bool { throw std::runtime_error("closed"); });
        CHECK_THROWS(run(bad, editArgs("f", "old", "ours")));
        CHECK(f.get("f") == "old");
    }
    CHECK(std::distance(fs::directory_iterator(f.root), fs::directory_iterator{}) == 1);
}

TEST_CASE("same-file writes and edits queue across tools, other files do not block") {
    Fixture f;
    f.put("f", "initial");
    std::promise<void> entered, release;
    auto gate = release.get_future().share();
    auto first = createWriteTool(f.root, [&](const auto&, const auto&) {
        entered.set_value();
        return gate.wait_for(5s) == std::future_status::ready;
    });
    auto a = std::async(std::launch::async, [&] { run(first, writeArgs("f", "first")); });
    REQUIRE(entered.get_future().wait_for(2s) == std::future_status::ready);
    auto edit = createEditTool(f.root, yes);
    auto b = std::async(std::launch::async, [&] { run(edit, editArgs("./f", "first", "second")); });
    auto write = createWriteTool(f.root, yes);
    auto c = std::async(std::launch::async, [&] { run(write, writeArgs("g", "independent")); });
    CHECK(c.wait_for(2s) == std::future_status::ready);
    ai::CancellationToken token;
    auto cancelled =
        std::async(std::launch::async, [&] { run(write, writeArgs("f", "cancelled"), token); });
    CHECK(cancelled.wait_for(50ms) == std::future_status::timeout);
    token.request();
    CHECK(cancelled.wait_for(2s) == std::future_status::ready);
    CHECK(b.wait_for(0s) == std::future_status::timeout);
    release.set_value();
    CHECK_THROWS_AS(cancelled.get(), Error);
    a.get();
    b.get();
    c.get();
    CHECK(f.get("f") == "second");
    CHECK(f.get("g") == "independent");
}
TEST_CASE("second writer previews only the committed version from the first writer") {
    Fixture f;
    std::promise<void> started, release;
    auto gate = release.get_future().share();
    auto first = createWriteTool(f.root, [&](const auto&, const auto&) {
        started.set_value();
        return gate.wait_for(5s) == std::future_status::ready;
    });
    auto a = std::async(std::launch::async, [&] { run(first, writeArgs("new", "one")); });
    REQUIRE(started.get_future().wait_for(2s) == std::future_status::ready);
    std::string diff;
    auto second = createWriteTool(f.root, [&](const FileChange& c, const auto&) {
        diff = c.diff;
        return true;
    });
    auto b = std::async(std::launch::async, [&] { run(second, writeArgs("./new", "two")); });
    CHECK(b.wait_for(50ms) == std::future_status::timeout);
    release.set_value();
    a.get();
    b.get();
    CHECK(diff.find("-one") != std::string::npos);
    CHECK(f.get("new") == "two");
}

#ifndef _WIN32
TEST_CASE("a replaced directory, changed permissions and redirected file invalidate approval") {
    Fixture f;
    fs::create_directory(f.root / "sub");
    f.put("sub/f", "one");
    SUBCASE("parent replaced before creation") {
        auto write = createWriteTool(f.root, [&](const auto&, const auto&) {
            fs::rename(f.root / "sub", f.root / "moved");
            fs::create_directory(f.root / "sub");
            return true;
        });
        CHECK_THROWS_AS(run(write, writeArgs("sub/deep/new", "two")), Error);
        CHECK_FALSE(fs::exists(f.root / "sub/deep"));
        CHECK_FALSE(fs::exists(f.root / "moved/deep"));
    }
    SUBCASE("target redirected") {
        auto write = createWriteTool(f.root, [&](const auto&, const auto&) {
            fs::rename(f.root / "sub/f", f.root / "old");
            fs::create_symlink(f.root / "old", f.root / "sub/f");
            return true;
        });
        CHECK_THROWS_AS(run(write, writeArgs("sub/f", "two")), Error);
        CHECK(f.get("old") == "one");
    }
    SUBCASE("permissions changed") {
        auto write = createWriteTool(f.root, [&](const auto&, const auto&) {
            fs::permissions(f.root / "sub/f", fs::perms::owner_read);
            return true;
        });
        CHECK_THROWS_AS(run(write, writeArgs("sub/f", "two")), Error);
        CHECK_THROWS_AS(run(createWriteTool(f.root, yes), writeArgs("sub/f", "two")), Error);
        CHECK(f.get("sub/f") == "one");
    }
}
#endif

void checkAgentMutation(const std::string& tool) {
    Fixture f;
    f.put("f", "old");
    int approvals = 0, before = 0, after = 0, turn = 0;
    const auto callId = tool + "-id";
    bool invalid = false, blocked = false, denied = false;
    SUBCASE("allowed") {}
    SUBCASE("invalid arguments") { invalid = true; }
    SUBCASE("blocked before approval") { blocked = true; }
    SUBCASE("denied on diff") { denied = true; }
    agent::AgentLoopConfig cfg;
    cfg.model.api = "openai-completions";
    cfg.model.provider = "consumer";
    cfg.model.id = "scripted";
    std::string approvedId;
    auto approve = [&](const FileChange& change, const auto&) {
        ++approvals;
        approvedId = change.call.toolCallId;
        return !denied;
    };
    cfg.tools = {tool == "edit" ? createEditTool(f.root, approve) : createWriteTool(f.root, approve)};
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
            call.id = callId;
            call.name = tool;
            call.arguments = tool == "edit" ? editArgs("f", "old", "new") : writeArgs("f", "new");
            if (invalid) call.arguments.erase(tool == "edit" ? "newText" : "content");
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
    app.agent().prompt(tool).get();
    const auto state = app.agent().state();
    REQUIRE(state.messages.size() == 4);
    const auto& result = std::get<ai::ToolResultMessage>(state.messages.at(2));
    CHECK(result.toolCallId == callId);
    const bool failed = invalid || blocked || denied;
    CHECK(result.isError == failed);
    CHECK(before == (invalid ? 0 : 1));
    CHECK(approvals == ((invalid || blocked) ? 0 : 1));
    if (approvals) CHECK(approvedId == callId);
    CHECK(after == approvals);
    CHECK(f.get("f") == (failed ? "old" : "new"));
}

TEST_CASE("agent validates before host hooks and returns the original call id") {
    SUBCASE("edit") { checkAgentMutation("edit"); }
    SUBCASE("write") { checkAgentMutation("write"); }
}
} // namespace
