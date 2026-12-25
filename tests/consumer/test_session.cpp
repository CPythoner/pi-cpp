#include <pi/coding-agent/session.hpp>
#include <pi/coding-agent/coding_agent.hpp>
#include <pi/coding-agent/tools.hpp>
#include <doctest/doctest.h>

#include <chrono>
#include <fstream>
#include <sstream>

namespace {
using namespace pi;
using namespace pi::coding_agent;
using Json = nlohmann::json;
namespace fs = std::filesystem;

std::string readFile(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("fixture not found");
    return {std::istreambuf_iterator<char>(input), {}};
}

struct Project {
    fs::path base =
        fs::temp_directory_path() /
        ("picpp-session-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::path root = base / fs::u8path("项目");
    fs::path file = base / fs::u8path("会话.jsonl");
    Project() {
        if (!fs::create_directory(base)) throw std::runtime_error("fixture exists");
        fs::create_directory(root);
    }
    ~Project() {
        std::error_code ec;
        fs::remove_all(base, ec);
    }
    void put(const std::string& bytes) const { std::ofstream(file, std::ios::binary) << bytes; }
};

TEST_CASE("v3 preserves all entry kinds and restores only the latest leaf after compaction") {
    auto input = readFile(PI_SESSION_FIXTURE);
    auto doc = parseSession(input);
    REQUIRE(doc.entries.size() == 11);
    CHECK(doc.header.wire.at("future") == 123);
    CHECK(doc.entries[7].kind == SessionEntryKind::Compaction);
    std::istringstream expected(input), actual(doc.dump());
    std::string a, b;
    while (std::getline(expected, a)) {
        REQUIRE(std::getline(actual, b).good());
        CHECK(Json::parse(a) == Json::parse(b));
    }
    CHECK_FALSE(static_cast<bool>(std::getline(actual, b)));
    auto context = doc.context();
    CHECK(context.thinkingLevel == "medium");
    REQUIRE(context.model.has_value());
    CHECK(context.model->model == "group/one");
    REQUIRE(context.messages.size() == 4);
    CHECK(std::get<agent::CompactionSummaryMessage>(context.messages[0]).summary == "summary");
    CHECK(std::get<agent::CustomMessage>(context.messages[1]).timestamp == 1798070400000LL);
    CHECK(std::get<agent::BranchSummaryMessage>(context.messages[2]).summary == "branch");
    CHECK(std::get<std::string>(std::get<ai::UserMessage>(context.messages[3]).content) == "继续");
}

TEST_CASE("exclusive create, stale writer detection and prefix-preserving append") {
    Project p;
    auto temporary = makeSessionHeader(p.root, "memory");
    CHECK(temporary.wire.at("id") == "memory");
    CHECK(temporary.wire.at("version") == 3);
    CHECK_THROWS(SessionStore::create(p.file, p.root, "../unsafe"));
    CHECK_FALSE(fs::exists(p.file));
    auto store = SessionStore::create(p.file, p.root, "test-1");
#ifndef _WIN32
    CHECK((fs::status(p.file).permissions() & (fs::perms::group_all | fs::perms::others_all)) ==
          fs::perms::none);
#endif
    auto header = readFile(p.file);
    CHECK_THROWS(SessionStore::create(p.file, p.root, "other"));
    CHECK_THROWS(SessionStore::open(p.file, p.base));
    auto other = SessionStore::open(p.file, p.root);
    auto id = store.appendMessage(ai::UserMessage{"中文", 50});
    CHECK(id.size() == 8);
    auto prefix = readFile(p.file);
    CHECK(prefix.find(header) == 0);
    CHECK_THROWS(other.append({{"type", "session_info"}}));
    CHECK_THROWS(store.append({{"type", "session_info"}, {"parentId", nullptr}}));
    CHECK_THROWS(
        store.append({{"type", "custom"}, {"customType", "x"}, {"data", {{"API_Key", "secret"}}}}));
    CHECK_THROWS(store.append(
        {{"type", "model_change"}, {"provider", "p"}, {"modelId", "x"}, {"headers", Json::object()}}));
    CHECK_THROWS(store.append({{"type", "custom_message"}, {"customType", "x"}, {"content", "text"}}));
    CHECK(readFile(p.file) == prefix);
    prefix.pop_back();
    prefix.insert(prefix.find('\n'), "\r");
    p.put(prefix);
    CHECK_THROWS(store.append({{"type", "session_info"}}));
    auto fresh = SessionStore::open(p.file, p.root);
    fresh.append({{"type", "label"}, {"targetId", id}});
    CHECK(readFile(p.file).find(prefix + "\n") == 0);
    auto doc = SessionStore::open(p.file, p.root).document();
    REQUIRE(doc.entries.size() == 2);
    CHECK(doc.entries[0].wire.at("parentId").is_null());
    CHECK(doc.entries[1].wire.at("parentId") == id);
}

TEST_CASE("append every wire variant, reopen and verify the entire chain") {
    Project p;
    auto store = SessionStore::create(p.file, p.root, "round-trip");
    auto fixture = parseSession(readFile(PI_SESSION_FIXTURE));
    std::vector<std::string> ids;
    for (const auto& entry : fixture.entries) {
        auto row = entry.wire;
        for (const auto* key : {"id", "parentId", "timestamp"})
            row.erase(key);
        if (row.contains("targetId")) row["targetId"] = ids.at(0);
        if (row.contains("fromId")) row["fromId"] = ids.at(0);
        if (row.contains("firstKeptEntryId")) row["firstKeptEntryId"] = ids.at(1);
        ids.push_back(store.append(row));
    }
    auto doc = SessionStore::open(p.file, p.root).document();
    REQUIRE(doc.entries.size() == fixture.entries.size());
    for (std::size_t i = 0; i < ids.size(); ++i) {
        auto& row = doc.entries[i].wire;
        CHECK(row == store.document().entries[i].wire);
        CHECK(row.at("id") == ids[i]);
        if (i) CHECK(row.at("parentId") == ids[i - 1]);
    }
    CHECK(doc.entries.front().wire.at("message").at("extra") == "保留");
    CHECK(doc.context().messages.size() == 5);
}

TEST_CASE("reject unsafe or unsupported rows without losing the last good state") {
    Project p;
    auto store = SessionStore::create(p.file, p.root, "bounds");
    auto header = readFile(p.file);
    CHECK_THROWS(store.append({{"type", "unknown"}}));
    CHECK_THROWS(store.append(
        {{"type", "message"}, {"message", {{"role", "user"}, {"timestamp", 1}, {"content", 42}}}}));
    CHECK_THROWS(store.append(
        {{"type", "compaction"}, {"summary", "lost"}, {"firstKeptEntryId", "a"}, {"tokensBefore", -1}}));
    CHECK_THROWS(store.append({{"type", "label"}, {"targetId", "id"}, {"label", false}}));
    CHECK_THROWS(store.append(
        {{"type", "session_info"}, {"name", std::string("bad\0value", 9)}, {"token", "sensitive"}}));
    CHECK(readFile(p.file) == header);
    CHECK_THROWS(parseSession(header + std::string(129, '[') + std::string(129, ']')));
    CHECK_THROWS(parseSession(header + std::string(32 * 1024 * 1024, ' ')));
    auto invalid = store.document().header.wire;
    invalid["timestamp"] = "2026-02-30T01:00:00.000Z";
    CHECK_THROWS(parseSession(invalid.dump()));
    CHECK_THROWS(parseSession(header + invalid.dump()));
    CHECK_THROWS(parseSession(header.substr(0, header.size() - 1) + std::string(1, '\0') + "trailing"));
}

TEST_CASE("invalid session data never rewrites the input") {
    Project p;
    auto store = SessionStore::create(p.file, p.root, "s01");
    store.append({{"type", "session_info"}});
    auto text = readFile(p.file);
    auto doc = store.document();
    Json row = doc.entries[0].wire;
    row["parentId"] = "missing";
    auto header = doc.header.wire;
    header["version"] = 2;
    for (const auto& bad : std::vector<std::string>{
             "", "{bad}\n" + text, header.dump(),
             R"({"version":1,"scope":"old","id":"x","title":"legacy"})"
             "\n"
             R"({"turn":[]})",
             text + doc.entries[0].wire.dump(), doc.header.wire.dump() + "\n" + row.dump()}) {
        p.put(bad);
        CHECK_THROWS(SessionStore::open(p.file, p.root));
        CHECK(readFile(p.file) == bad);
    }
    auto broken = doc.header.wire.dump() + "\r\n{bad\n\n" + doc.entries[0].wire.dump() + "\r\n{";
    p.put(broken);
    auto recovered = SessionStore::open(p.file, p.root);
    CHECK(recovered.document().skippedLines == std::vector<std::size_t>{2, 5});
    CHECK(recovered.document().entries.size() == 1);
    CHECK_THROWS(recovered.document().context());
    CHECK_THROWS(recovered.append({{"type", "session_info"}}));
    CHECK(readFile(p.file) == broken);
    fs::create_hard_link(p.file, p.base / "alias");
    CHECK_THROWS(SessionStore::open(p.file, p.root));
#ifndef _WIN32
    fs::remove(p.file);
    fs::create_symlink(p.base / "alias", p.file);
    CHECK_THROWS(SessionStore::open(p.file, p.root));
#endif
}

TEST_CASE("restoring history does not replay a write or leak assistant diagnostics") {
    Project p;
    auto store = SessionStore::create(p.file, p.root, "resume");
    store.append({{"type", "model_change"}, {"provider", "old"}, {"modelId", "old"}});
    store.appendMessage(ai::UserMessage{"write", 1});
    ai::AssistantMessage old;
    old.provider = "local";
    old.api = "openai-completions";
    old.model = "script";
    old.content = {ai::ToolCall{"id", "write", {{"path", "target"}, {"content", "x"}}, {}}};
    old.stopReason = ai::StopReason::ToolUse;
    old.diagnostics = std::vector<ai::Diagnostic>{{"private", 1, {}, "never-save"}};
    store.appendMessage(old);
    store.appendMessage(ai::ToolResultMessage{"id", "write", {ai::TextContent{"ok", {}}}, {}, false, 3});
    CHECK(readFile(p.file).find("never-save") == std::string::npos);
    auto context = SessionStore::open(p.file, p.root).document().context();
    REQUIRE(context.model.has_value());
    CHECK(context.model->model == "script");
    REQUIRE(context.messages.size() == 3);
    agent::AgentLoopConfig cfg;
    cfg.model.api = old.api;
    cfg.model.provider = old.provider;
    cfg.model.id = old.model;
    cfg.convertToLlm = sessionToLlm;
    int approvals = 0;
    cfg.tools = {createWriteTool(p.root, [&](const auto&, const auto&) {
        ++approvals;
        return false;
    })};
    ai::Context seen;
    cfg.streamFn = [&](const auto&, const ai::Context& request, const auto&) {
        seen = request;
        auto stream = ai::createAssistantMessageEventStream();
        ai::AssistantMessage reply;
        stream.push(ai::EvStart{reply});
        reply.content = {ai::TextContent{"done", {}}};
        stream.push(ai::EvDone{reply.stopReason, reply});
        return stream;
    };
    agent::AgentOptions options;
    options.initialMessages = context.messages;
    CodingAgent app(p.root, cfg, options);
    app.agent().prompt("next").get();
    REQUIRE(seen.messages.size() == 4);
    CHECK(std::get<ai::ToolResultMessage>(seen.messages[2]).toolCallId == "id");
    CHECK(approvals == 0);
    CHECK_FALSE(fs::exists(p.root / "target"));
    CHECK(store.document().entries.size() == 4);
}

TEST_CASE("branch indices follow ancestors from a selected row and exclude siblings") {
    auto doc = parseSession(readFile(PI_SESSION_FIXTURE));
    auto active = doc.branch();
    REQUIRE(active.size() == 10);
    CHECK(active.back() == 10);
    CHECK(active[8] == 8);
    const auto sibling = doc.branch("0000000a");
    REQUIRE_FALSE(sibling.empty());
    CHECK(sibling.front() == 0);
    CHECK(sibling.back() == 9);
    CHECK(doc.branch("missing").empty());
}

TEST_CASE("memory sessions save exclusively and copies retain entry ids and unknown fields") {
    Project p;
    auto store = SessionStore::inMemory(p.root, "mem");
    CHECK(store.file().empty());
    store.append({{"type", "custom"}, {"customType", "sample"}, {"data", {{"opaque", 42}}}});
    store.appendMessage(ai::UserMessage{"中文", 50});
    CHECK_FALSE(fs::exists(p.file));
    auto disk = store.saveAs(p.file, "mem");
    const auto before = readFile(p.file);
    CHECK(before == store.document().dump());
    CHECK_THROWS(disk.saveAs(p.file, "other"));
    CHECK_THROWS(disk.saveAs(p.base / "dup.jsonl", "mem"));
    CHECK(readFile(p.file) == before);
    auto copy = disk.saveAs(p.base / "copy.jsonl", "other");
    CHECK(copy.document().entries.at(0).wire == disk.document().entries.at(0).wire);
    copy.appendMessage(ai::UserMessage{"more", 51});
    CHECK(readFile(p.file) == before);
    CHECK(SessionStore::find(p.base, p.root, "mem")->file() == fs::absolute(p.file));
    CHECK_FALSE(SessionStore::find(p.base, p.base, "mem"));
    CHECK_FALSE(SessionStore::find(p.base, p.root, "missing"));
    fs::copy_file(p.file, p.base / "dup.jsonl");
    CHECK_THROWS(SessionStore::find(p.base, p.root, "mem"));
}

TEST_CASE("snapshot rejects credential fields, damaged documents and stale sources") {
    Project p;
    auto dest = p.base / "out.jsonl";
    auto memory = SessionStore::inMemory(p.root, "test");
    memory.append({{"type", "custom"}, {"customType", "x"}, {"data", {{"apiKey", "fake"}}}});
    CHECK_THROWS(memory.saveAs(dest, "test"));
    auto disk = SessionStore::create(p.file, p.root, "old");
    auto writer = SessionStore::open(p.file, p.root);
    writer.append({{"type", "session_info"}, {"name", "newer"}});
    CHECK_THROWS(disk.saveAs(dest, "copy"));
    p.put(readFile(p.file) + "{truncated\n");
    auto damaged = SessionStore::open(p.file, p.root);
    CHECK_THROWS(damaged.saveAs(dest, "copy"));
    CHECK_THROWS(damaged.document().branch());
    CHECK_FALSE(fs::exists(dest));
}

TEST_CASE("tree is iterative, chronological among siblings and resolves labels globally") {
    Project p;
    auto doc = parseSession(readFile(PI_SESSION_FIXTURE));
    doc.entries[9].timestampMillis -= 1;
    const auto tree = doc.tree();
    REQUIRE(tree.size() == doc.entries.size());
    CHECK(tree[0].index == 0);
    REQUIRE(tree[0].labelIndex);
    CHECK(*tree[0].labelIndex == 5);
    CHECK(tree[1].index == 9);
    CHECK(tree[1].depth == 1);
    CHECK(tree[2].index == 1);
    CHECK(tree.back().depth == 9);
    auto memory = SessionStore::inMemory(p.root, "memory");
    CHECK(memory.document().tree().empty());
    const auto first = memory.appendMessage(ai::UserMessage{"first", 1});
    memory.append({{"type", "label"}, {"targetId", first}, {"label", "one"}});
    memory.append({{"type", "label"}, {"targetId", first}});
    CHECK_FALSE(memory.document().tree().front().labelIndex);
    doc.skippedLines.push_back(1);
    CHECK_THROWS(doc.tree());
    doc.entries.clear();
    doc.skippedLines.clear();
    for (int i = 0; i < 20000; ++i) {
        Json row{{"id", std::to_string(i)}, {"parentId", i ? Json(std::to_string(i - 1)) : Json(nullptr)}};
        doc.entries.push_back({SessionEntryKind::Custom, std::move(row), i});
    }
    CHECK(doc.tree().back().depth == 19999);
}

TEST_CASE("fork before a user turn preserves the selected ancestry without modifying the source") {
    Project p;
    auto doc = parseSession(readFile(PI_SESSION_FIXTURE));
    doc.header.wire["cwd"] = fs::canonical(p.root).u8string();
    const auto bytes = doc.dump();
    p.put(bytes);
    auto source = SessionStore::open(p.file, p.root);
    CHECK_THROWS(source.forkBefore("missing", "new"));
    CHECK_THROWS(source.forkBefore("00000002", "new"));
    CHECK_THROWS(source.forkBefore("00000001", "s01"));
    CHECK(source.forkBefore("00000001", "empty").document().entries.empty());
    auto fork = source.forkBefore("0000000b", "new");
    const auto& branch = fork.document();
    CHECK(fork.file().empty());
    CHECK(branch.header.wire.at("parentSession") == source.file().u8string());
    CHECK(branch.header.wire.at("id") == "new");
    CHECK(branch.header.wire.at("future") == 123);
    REQUIRE(branch.entries.size() == 9);
    CHECK(branch.entries[5].wire.at("parentId") == "00000005");
    CHECK(branch.entries.back().kind == SessionEntryKind::Label);
    CHECK(branch.entries.back().wire.at("parentId") == "00000009");
    CHECK(branch.context().messages.size() == 3);
    auto sibling = source.forkBefore("0000000a", "other");
    REQUIRE(sibling.document().entries.size() == 2);
    CHECK(sibling.document().entries.front().wire == doc.entries.front().wire);
    CHECK(sibling.document().entries.back().wire.at("label") == "point");
    auto disk = sibling.saveAs(p.base / "child.jsonl", "other");
    disk.appendMessage(ai::UserMessage{"replacement", 3});
    CHECK(SessionStore::open(disk.file(), p.root).document().context().messages.size() == 2);
    CHECK(readFile(p.file) == bytes);
    source.append({{"type", "label"}, {"targetId", "00000001"}, {"label", "updated"}});
    CHECK(source.forkBefore("0000000a", "next").document().entries.back().wire.at("label") == "updated");
    source.append({{"type", "label"}, {"targetId", "00000001"}});
    CHECK(source.forkBefore("0000000a", "last").document().entries.size() == 1);
    p.put(bytes + "{broken\n");
    CHECK_THROWS(source.forkBefore("00000001", "stale"));
    CHECK_THROWS(SessionStore::open(p.file, p.root).forkBefore("00000001", "damaged"));
}
} // namespace
