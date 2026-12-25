#include <pi/coding-agent/session.hpp>
#include <pi/coding-agent/coding_agent.hpp>
#include <pi/coding-agent/tools.hpp>
#include <doctest/doctest.h>

#include <chrono>
#include <fstream>
#include <limits>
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

TEST_CASE("navigation only appends at the active leaf, preserving sibling paths and the source prefix") {
    Project p;
    auto s = SessionStore::create(p.file, p.root, "nav");
    const auto root = s.appendMessage(ai::UserMessage{"first", 1});
    const auto shared = s.append({{"type", "session_info"}, {"name", "shared"}});
    const auto a = s.appendMessage(ai::UserMessage{"left", 2});
    const auto old = s.append({{"type", "session_info"}, {"name", "old"}});
    const auto bytes = readFile(p.file);
    CHECK_THROWS(s.navigate("missing"));
    CHECK(s.navigate(old).messages.size() == 2);
    CHECK(s.navigate(a).messages.size() == 1);
    CHECK(s.document().branch().back() == 1);
    CHECK(readFile(p.file) == bytes);
    auto copy = s.saveAs(p.base / "other.jsonl", "copy");
    CHECK(copy.document().branch() == s.document().branch());
    const auto right = s.appendMessage(ai::UserMessage{"right", 3});
    CHECK(s.document().entries.back().wire.at("parentId") == shared);
    CHECK(s.document().abandoned(old) == std::vector<std::size_t>{4});
    const auto ctx = s.navigate(old, BranchSummary{"explored right", {{"key", 1}}, true});
    REQUIRE(ctx.messages.size() == 3);
    CHECK(std::get<agent::BranchSummaryMessage>(ctx.messages.back()).summary == "explored right");
    const auto summary = s.document().entries.back().wire;
    CHECK(summary.at("parentId") == old);
    CHECK(summary.at("fromId") == old);
    CHECK(summary.at("fromHook") == true);
    CHECK(summary.at("details").at("key") == 1);
    CHECK(readFile(p.file).find(bytes) == 0);
    CHECK(SessionStore::open(p.file, p.root).document().branch() == s.document().branch());
    CHECK(s.navigate(right).messages.size() == 1);
    CHECK(s.navigate(root).messages.empty());
    CHECK_FALSE(s.document().leaf);
    CHECK(s.document().branch().empty());
    s.appendMessage(ai::UserMessage{"other root", 4});
    CHECK(s.document().entries.back().wire.at("parentId").is_null());
    CHECK(s.document().abandoned(root) == std::vector<std::size_t>{6});
    s.navigate(root, BranchSummary{"fresh", {}, false});
    CHECK(s.document().entries.back().wire.at("fromId") == "root");
    CHECK(s.document().entries.back().wire.at("parentId").is_null());
    CHECK(s.document().branch(old).size() == 4);
    const auto before = readFile(p.file);
    const auto leaf = s.document().leaf;
    CHECK_THROWS(s.navigate(old, BranchSummary{"bad", {{"apiKey", "secret"}}, true}));
    CHECK(s.document().leaf == leaf);
    CHECK(readFile(p.file) == before);
    p.put(before + "{}\n");
    CHECK_THROWS(s.navigate(shared));
    CHECK(s.document().leaf == leaf);
}

TEST_CASE("branch summary request uses only the abandoned branch and never invokes tools") {
    Project p;
    auto s = SessionStore::inMemory(p.root, "nav");
    auto point = s.appendMessage(ai::UserMessage{"common", 1});
    s.append({{"type", "branch_summary"}, {"summary", "prior"}, {"fromId", point},
              {"details", {{"readFiles", {"a", "b"}}, {"modifiedFiles", {"a"}}}}});
    s.appendMessage(ai::UserMessage{"abandoned", 2});
    ai::AssistantMessage tool;
    tool.content = {ai::ToolCall{"1", "edit", {{"path", "input.cpp"}, {"oldText", "private"}}, {}}};
    s.appendMessage(tool);
    s.append({{"type", "message"}, {"message", {{"role", "toolResult"}, {"timestamp", 3},
              {"toolCallId", "1"}, {"toolName", "edit"}, {"isError", false},
              {"content", Json::array({{{"type", "text"}, {"text", "private result"}}})}}}});
    agent::AgentLoopConfig cfg;
    int calls = 0;
    cfg.streamFn = [&](const ai::Model&, const ai::Context& ctx, const ai::StreamOptions& opts) {
        ++calls;
        CHECK(ctx.tools.empty());
        CHECK(opts.maxTokens == 2048);
        const auto text = Json(ctx.messages).dump();
        CHECK(text.find("prior") != std::string::npos);
        CHECK(text.find("abandoned") != std::string::npos);
        CHECK(text.find("common") == std::string::npos);
        CHECK(text.find("private") == std::string::npos);
        CHECK(text.find("edit") != std::string::npos);
        ai::AssistantMessageEventStream stream;
        ai::AssistantMessage reply;
        reply.content = {ai::TextContent{"notes", {}}};
        stream.push(ai::EvDone{ai::StopReason::Stop, reply});
        return stream;
    };
    auto result = generateBranchSummary(s.document(), point, cfg);
    REQUIRE(result);
    CHECK(result->text.find("notes") != std::string::npos);
    CHECK(result->details.at("readFiles") == Json::array({"b"}));
    CHECK(result->details.at("modifiedFiles") == Json::array({"a", "input.cpp"}));
    auto cancel = std::make_shared<ai::CancellationToken>();
    cancel->request();
    CHECK_THROWS(generateBranchSummary(s.document(), point, cfg, cancel));
    cfg.model.contextWindow = 4;
    CHECK_THROWS(generateBranchSummary(s.document(), point, cfg));
    CHECK(calls == 1);
    CHECK(s.document().entries.size() == 5);
    CHECK_FALSE(generateBranchSummary(s.document(), s.document().entries.back().wire.at("id"), cfg));
}

TEST_CASE("manual compaction preserves the active suffix, refreshes a prior summary and detects stale results") {
    Project p;
    auto s = SessionStore::create(p.file, p.root, "compact");
    CHECK_FALSE(prepareCompaction(s.document()));
    auto first = s.appendMessage(ai::UserMessage{"history", 1});
    ai::AssistantMessage answer;
    answer.content = {ai::TextContent{"done", {}}};
    answer.usage.totalTokens = 40;
    s.appendMessage(answer);
    const auto keep = s.appendMessage(ai::UserMessage{"保留😀", 2});
    CHECK_FALSE(prepareCompaction(s.document()));
    const auto plan = prepareCompaction(s.document(), 1);
    REQUIRE(plan);
    CHECK(plan->tokensBefore == 41);
    CHECK(plan->firstKeptEntryId == keep);
    CHECK(plan->history.size() == 2);
    CHECK(plan->turnPrefix.empty());
    agent::AgentLoopConfig config;
    CompactionOptions options;
    options.keepRecentTokens = 1;
    options.customInstructions = "focus";
    int calls = 0;
    config.streamFn = [&](const ai::Model&, const ai::Context& ctx, const ai::StreamOptions& opts) {
        ++calls;
        CHECK(ctx.tools.empty());
        CHECK(opts.maxTokens == 13107);
        const auto text = Json(ctx.messages).dump();
        CHECK(text.find("focus") != std::string::npos);
        if (calls == 1) {
            CHECK(text.find("history") != std::string::npos);
            CHECK(text.find("保留") == std::string::npos);
        } else {
            CHECK(text.find("summary-one") != std::string::npos);
            CHECK(text.find("保留") != std::string::npos);
            CHECK(text.find("new tail") == std::string::npos);
        }
        ai::AssistantMessageEventStream stream;
        ai::AssistantMessage reply;
        reply.content = {ai::TextContent{calls == 1 ? "summary-one" : "summary-two", {}}};
        stream.push(ai::EvDone{ai::StopReason::Stop, reply});
        return stream;
    };
    const auto original = readFile(p.file);
    CHECK_THROWS(generateCompaction(s.document(), config));
    auto cancel = std::make_shared<ai::CancellationToken>();
    cancel->request();
    CHECK_THROWS(generateCompaction(s.document(), config, options, cancel));
    CHECK(calls == 0);
    auto row = generateCompaction(s.document(), config, options);
    CHECK(readFile(p.file) == original);
    auto bad = row;
    bad.firstKeptEntryId = "invalid";
    CHECK_THROWS(s.appendCompaction(bad));
    bad = row;
    bad.summary = "  ";
    CHECK_THROWS(s.appendCompaction(bad));
    CHECK(readFile(p.file) == original);
    auto stale = s;
    const auto id = s.appendCompaction(row);
    CHECK_THROWS(stale.appendCompaction(row));
    CHECK_THROWS(s.appendCompaction(row));
    CHECK(readFile(p.file).find(original) == 0);
    CHECK_FALSE(prepareCompaction(s.document(), 1));
    auto restored = SessionStore::open(p.file, p.root);
    const auto& wire = restored.document().entries.back().wire;
    CHECK(wire.at("type") == "compaction");
    CHECK(wire.at("id") == id);
    CHECK(wire.at("parentId") == keep);
    CHECK(wire.at("tokensBefore") == 41);
    CHECK(wire.at("fromHook") == false);
    CHECK(wire.at("details").at("readFiles").empty());
    auto messages = restored.document().context().messages;
    REQUIRE(messages.size() == 2);
    CHECK(std::get<agent::CompactionSummaryMessage>(messages.front()).summary == "summary-one");
    restored.appendMessage(ai::UserMessage{"new tail", 3});
    auto again = generateCompaction(restored.document(), config, options);
    auto prior = restored;
    prior.navigate(first);
    CHECK_THROWS(prior.appendCompaction(again));
    restored.appendCompaction(again);
    messages = restored.document().context().messages;
    REQUIRE(messages.size() == 2);
    CHECK(std::get<agent::CompactionSummaryMessage>(messages.front()).summary == "summary-two");
    CHECK(calls == 2);
    CHECK(restored.navigate(id).messages.size() == 2);
    CHECK(restored.document().branch(first).size() == 1);
}

TEST_CASE("split turn compaction keeps the tool group intact and never commits a partial result") {
    Project p;
    auto s = SessionStore::inMemory(p.root, "tool-turn");
    s.appendMessage(ai::UserMessage{"old", 1});
    s.appendMessage(ai::UserMessage{"request", 2});
    ai::AssistantMessage action;
    action.content = {ai::ToolCall{"tc", "read", {{"path", "example.txt"}}, {}}};
    s.appendMessage(action);
    s.append({{"type", "message"}, {"message", {{"role", "toolResult"}, {"timestamp", 3},
              {"toolCallId", "tc"}, {"toolName", "read"}, {"isError", false},
              {"content", Json::array({{{"type", "text"}, {"text", "result data"}}})}}}});
    ai::AssistantMessage final;
    final.content = {ai::TextContent{"kept-msg", {}}};
    auto keep = s.appendMessage(final);
    auto plan = prepareCompaction(s.document(), 3);
    REQUIRE(plan);
    CHECK(plan->firstKeptEntryId == keep);
    CHECK(plan->history.size() == 1);
    CHECK(plan->turnPrefix.size() == 3);
    CompactionOptions options;
    options.keepRecentTokens = 3;
    agent::AgentLoopConfig cfg;
    int calls = 0;
    cfg.streamFn = [&](const ai::Model&, const ai::Context& ctx, const ai::StreamOptions&) {
        const auto text = Json(ctx.messages).dump();
        CHECK(ctx.tools.empty());
        CHECK(text.find("kept-msg") == std::string::npos);
        ++calls;
        if (calls % 2 == 0) CHECK(text.find("result data") != std::string::npos);
        ai::AssistantMessageEventStream stream;
        ai::AssistantMessage msg;
        msg.content = {ai::TextContent{calls % 2 ? "earlier" : "prefix", {}}};
        stream.push(ai::EvDone{calls == 2 ? ai::StopReason::Length : ai::StopReason::Stop, msg});
        return stream;
    };
    auto before = s.document().dump();
    CHECK_THROWS(generateCompaction(s.document(), cfg, options));
    CHECK(s.document().dump() == before);
    auto result = generateCompaction(s.document(), cfg, options);
    auto invalid = result;
    invalid.firstKeptEntryId = s.document().entries.at(3).wire.at("id").get<std::string>();
    CHECK_THROWS(s.appendCompaction(invalid));
    CHECK(s.document().dump() == before);
    CHECK(result.details.at("readFiles") == Json::array({"example.txt"}));
    CHECK(result.summary.find("earlier") != std::string::npos);
    CHECK(result.summary.find("prefix") != std::string::npos);
    CHECK(calls == 4);
}

TEST_CASE("automatic compaction requires fresh usage or an unambiguous recoverable overflow") {
    using Action = AutoCompactionAction;
    using Phase = AutoCompactionPhase;
    Project p;
    auto session = SessionStore::inMemory(p.root, "auto");
    ai::Model model;
    model.provider = "fixture";
    model.id = "demo";
    model.contextWindow = 100;
    CompactionOptions settings;
    settings.keepRecentTokens = 2;
    settings.reserveTokens = 20;
    session.appendMessage(ai::UserMessage{"old", 1});
    session.appendMessage(ai::UserMessage{"pending request", 2});
    ai::AssistantMessage reply;
    reply.provider = model.provider;
    reply.model = model.id;
    const auto decide = [&](Phase phase = Phase::AfterTurn) {
        auto copy = session;
        copy.appendMessage(reply);
        return autoCompactionAction(copy.document(), model, phase, settings);
    };
    CHECK(decide() == Action::None);
    reply.usage.input = 79;
    reply.usage.cacheRead = 1;
    CHECK(decide() == Action::None);
    reply.usage.output = 1;
    CHECK(decide() == Action::Threshold);
    CHECK(decide(Phase::BeforePrompt) == Action::Threshold);
    CHECK(decide(Phase::AfterRetry) == Action::None);
    reply.usage.input = 100;
    CHECK(decide() == Action::Overflow);
    reply.stopReason = ai::StopReason::Length;
    CHECK(decide() != Action::Retry);
    reply.usage.output = 0;
    reply.usage.input = 98;
    CHECK(decide() == Action::Retry);
    reply.content = {ai::TextContent{"partial", {}}};
    CHECK(decide() != Action::Retry);
    reply.content.clear();
    reply.stopReason = ai::StopReason::Aborted;
    CHECK(decide() == Action::None);
    reply.stopReason = ai::StopReason::Error;
    reply.errorMessage = "HTTP 429";
    CHECK(decide() == Action::None);
    reply.errorMessage = "context_length_exceeded";
    CHECK(decide() == Action::Retry);
    CHECK(decide(Phase::BeforePrompt) == Action::None);
    CHECK(decide(Phase::AfterRetry) == Action::None);
    reply.model = "other";
    CHECK(decide() == Action::None);
    reply.model = model.id;
    settings.keepRecentTokens = 20000;
    CHECK(decide() == Action::None);
    settings.keepRecentTokens = 2;
    reply.stopReason = ai::StopReason::Stop;
    reply.errorMessage.reset();
    reply.usage.input = 85;
    reply.content = {ai::TextContent{"preserved", {}}};
    const auto kept = session.appendMessage(reply);
    session.appendMessage(ai::UserMessage{"new question", 3});
    reply.usage = {};
    CHECK(decide() == Action::Threshold);
    auto parent = session.document().entries.back().wire.at("id").get<std::string>();
    session.appendCompaction({"auto", parent, "checkpoint", kept, 86, {}, false});
    CHECK(decide() == Action::None);
    model.contextWindow = 0;
    reply.usage.input = 999;
    CHECK(decide() == Action::None);
}

TEST_CASE("session totals and current window are separate; old usage expires at compaction") {
    Project p;
    auto store = SessionStore::create(p.file, p.root, "stats");
    agent::AgentState state;
    CHECK_FALSE(getSessionStats(state).contextUsage);
    state.model.contextWindow = 100;
    auto inspect = [&] {
        state.messages = store.document().context().messages;
        return getSessionStats(state, &store);
    };
    const auto empty = inspect();
    REQUIRE(empty.contextUsage);
    CHECK(empty.contextUsage->tokens == 0);
    CHECK(empty.sessionFile == store.file());
    CHECK(empty.sessionId == "stats");
    store.appendMessage(ai::UserMessage{"中文😀a", 1});
    CHECK(inspect().contextUsage->tokens == 2);
    ai::AssistantMessage reply;
    reply.provider = "fixture";
    reply.model = "one";
    reply.usage.input = 20;
    reply.usage.output = 10;
    reply.usage.cacheRead = 5;
    reply.usage.cacheWrite = 3;
    reply.usage.totalTokens = 110;
    reply.usage.cost.total = 0.125;
    reply.content = {ai::ToolCall{"tc", "read", {{"path", "test"}}, {}}};
    const auto first = store.appendMessage(reply);
    const auto initial = inspect();
    CHECK(initial.toolCalls == 1);
    CHECK(initial.assistantMessages == 1);
    CHECK(initial.tokens.total == 38);
    CHECK(initial.contextUsage->tokens == 110);
    CHECK_FALSE(initial.contextUsage->estimated);
    CHECK(*initial.contextUsage->percent == doctest::Approx(110));
    const auto kept = store.appendMessage(ai::UserMessage{"next", 3});
    CHECK(inspect().contextUsage->tokens == 111);
    CHECK(inspect().contextUsage->estimated);
    reply.model = "two";
    reply.content.clear();
    reply.usage.cost.total = 0.25;
    const auto parent = store.appendMessage(reply);
    CHECK(inspect().cost == 0.375);
    store.appendCompaction({"stats", parent, "checkpoint", kept, 110, {}, false});
    const auto before = readFile(p.file);
    const auto compact = inspect();
    CHECK(compact.totalMessages == 3);
    CHECK(compact.userMessages == 1);
    CHECK(compact.assistantMessages == 1);
    CHECK(compact.tokens.total == 38);
    CHECK(compact.cost == 0.25);
    CHECK_FALSE(compact.contextUsage->tokens);
    CHECK_FALSE(compact.contextUsage->percent);
    CHECK_FALSE(getSessionStats(state).contextUsage->tokens);
    CHECK(readFile(p.file) == before);
    reply.stopReason = ai::StopReason::Error;
    store.appendMessage(reply);
    CHECK_FALSE(inspect().contextUsage->tokens);
    reply.stopReason = ai::StopReason::Stop;
    reply.usage = {};
    store.appendMessage(reply);
    CHECK_FALSE(inspect().contextUsage->tokens);
    reply.usage.input = 19;
    store.appendMessage(reply);
    const auto refreshed = inspect();
    CHECK(refreshed.contextUsage->tokens == 19);
    CHECK(refreshed.tokens.input == 59);
    CHECK(refreshed.cost == 0.5);
    store.navigate(first);
    CHECK(inspect().tokens.total == 38);
    CHECK(inspect().cost == 0.125);
    CHECK(inspect().contextUsage->tokens == 110);
}

TEST_CASE("session totals reject invalid numbers instead of wrapping") {
    agent::AgentState state;
    ai::AssistantMessage reply;
    reply.usage.input = std::numeric_limits<std::int64_t>::max();
    reply.usage.output = 1;
    state.messages = {reply};
    CHECK_THROWS(getSessionStats(state));
    reply.usage.input = -1;
    state.messages = {reply};
    CHECK_THROWS(getSessionStats(state));
    reply.usage = {};
    reply.usage.cost.total = std::numeric_limits<double>::infinity();
    state.messages = {reply};
    CHECK_THROWS(getSessionStats(state));
}

TEST_CASE("streaming scan handles split UTF-8, CRLF, empty lines, missing LF and visitor errors") {
    Project p;
    const auto header = makeSessionHeader(p.root, "scan").wire.dump();
    Json row{{"type", "message"}, {"id", "a"}, {"parentId", nullptr},
             {"timestamp", "2026-12-25T00:00:00.000Z"},
             {"message", {{"role", "user"}, {"content", "中文😀"}, {"timestamp", 1}}}};
    auto raw = row.dump();
    std::string data = "\r\n" + header + "\r\n";
    data += std::string(65535 - data.size() - raw.find("中文"), ' ') + raw;
    p.put(data);
    std::size_t seen = 0;
    const auto result = scanSessionFile(p.file, [&](const SessionEntry& e) {
        CHECK(e.wire == row);
        ++seen;
    });
    CHECK(result.header.wire.at("id") == "scan");
    CHECK(result.entryCount == 1);
    CHECK(seen == 1);
    CHECK(result.skippedLines.empty());
    CHECK_THROWS_WITH(scanSessionFile(p.file, [](const SessionEntry&) {
        throw std::runtime_error("visitor stopped");
    }), "visitor stopped");
    auto s = SessionStore::open(p.file, p.root);
    CHECK(s.document().dump() == parseSession(data).dump());
    s.appendMessage(ai::UserMessage{std::string(150000, 'x'), 2});
    s.appendMessage(ai::UserMessage{"尾", 3});
    CHECK(readFile(p.file).find(data + "\n") == 0);
    CHECK(scanSessionFile(p.file, [](const SessionEntry&) {}).entryCount == 3);
    p.put(data + "\n\n{bad\r\n{");
    const auto damaged = scanSessionFile(p.file, [](const SessionEntry&) {});
    CHECK(damaged.skippedLines == std::vector<std::size_t>{5, 6});
    p.put(data + "\n" + raw);
    CHECK_THROWS(scanSessionFile(p.file, [](const SessionEntry&) {}));
    row["parentId"] = "absent";
    p.put(header + "\n" + row.dump());
    CHECK_THROWS(scanSessionFile(p.file, [](const SessionEntry&) {}));
}

TEST_CASE("an exact block boundary can be appended repeatedly without losing bytes") {
    Project p;
    const auto header = makeSessionHeader(p.root, "aligned").wire.dump();
    const auto bytes = header + std::string(65535 - header.size(), ' ') + "\n";
    p.put(bytes);
    auto s = SessionStore::open(p.file, p.root);
    s.appendMessage(ai::UserMessage{"one", 1});
    s.appendMessage(ai::UserMessage{"two", 2});
    CHECK(readFile(p.file).find(bytes) == 0);
    CHECK(SessionStore::open(p.file, p.root).document().entries.size() == 2);
    fs::resize_file(p.file, 256 * 1024 * 1024 + 1);
    CHECK_THROWS(SessionStore::open(p.file, p.root));
    CHECK_THROWS(scanSessionFile(p.file, [](const SessionEntry&) {}));
}

TEST_CASE("large sessions stream, reopen old branches and reject same-size edits") {
    Project p;
    auto header = makeSessionHeader(p.root, "large").wire.dump();
    Json row{{"type", "message"}, {"id", "root"}, {"parentId", nullptr},
             {"timestamp", "2026-12-25T00:00:00.000Z"},
             {"message", {{"role", "user"}, {"content", "root"}, {"timestamp", 1}}}};
    {
        std::ofstream out(p.file, std::ios::binary);
        out << header << '\n' << row.dump() << '\n';
        row["parentId"] = "root";
        row["message"]["content"] = std::string(128 * 1024, 'x');
        for (int i = 0; i < 256; ++i) {
            row["id"] = std::to_string(i);
            out << row.dump() << '\n';
        }
    }
    const auto original = fs::file_size(p.file);
    REQUIRE(original > 32 * 1024 * 1024);
    std::size_t seen = 0;
    auto scanned = scanSessionFile(p.file, [&](const SessionEntry&) { ++seen; });
    CHECK(seen == 257);
    CHECK(scanned.entryCount == seen);
    {
        auto store = SessionStore::find(p.base, p.root, "large");
        REQUIRE(store);
        CHECK(store->document().branch("0").size() == 2);
        store->appendMessage(ai::UserMessage{"continue", 4});
    }
    auto store = SessionStore::open(p.file, p.root);
    CHECK(store.document().context().messages.size() == 3);
    CHECK(store.document().branch("0").size() == 2);
    const auto length = fs::file_size(p.file);
    REQUIRE(length > original);
    const auto stamp = fs::last_write_time(p.file);
    {
        std::fstream edit(p.file, std::ios::binary | std::ios::in | std::ios::out);
        edit.seekp(16 * 1024 * 1024 + 64000);
        edit.put('z');
    }
    fs::last_write_time(p.file, stamp);
    CHECK_THROWS(store.appendMessage(ai::UserMessage{"stale", 5}));
    CHECK_THROWS(store.forkBefore("0", "child"));
    CHECK_THROWS(store.navigate("0"));
    CHECK_THROWS(store.saveAs(p.base / "other.jsonl", "copy"));
    CHECK(fs::file_size(p.file) == length);
    CHECK_FALSE(fs::exists(p.base / "other.jsonl"));
}
} // namespace
