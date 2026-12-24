#include <pi/coding-agent/coding_agent.hpp>
#include <pi/coding-agent/tools.hpp>
#include <doctest/doctest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <variant>

namespace {
namespace fs = std::filesystem;
using namespace pi;
using Json = nlohmann::json;

struct Workspace {
    fs::path root = fs::temp_directory_path() /
        ("picpp-read-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    Workspace() {
        if (!fs::create_directory(root)) throw std::runtime_error("temp directory exists");
    }
    ~Workspace() {
        std::error_code ignored;
        fs::remove_all(root, ignored);
    }
    void put(const std::string& path, const std::string& data) const {
        std::ofstream file(root / fs::u8path(path), std::ios::binary);
        file.exceptions(std::ios::badbit | std::ios::failbit);
        file << data;
    }
};

std::string text(const agent::AgentToolResult& result) {
    return std::get<ai::TextContent>(result.content.at(0)).text;
}

TEST_CASE("public coding agent runs read and honors the host decision") {
    Workspace w;
    w.put("sample", "a\nb\nc");
    bool deny = false, invalid = false;
    int before = 0, after = 0;
    SUBCASE("authorized") {}
    SUBCASE("missing path") { invalid = true; }
    SUBCASE("blocked") { deny = true; }
    agent::AgentLoopConfig cfg;
    cfg.model.api = "openai-completions";
    cfg.model.provider = "consumer";
    cfg.model.id = "scripted";
    cfg.beforeToolCall = [&](const agent::BeforeToolCallContext&, const ai::CancellationToken&) {
        ++before;
        return agent::BeforeToolCallDecision{deny, "declined"};
    };
    cfg.afterToolCall = [&](const auto&, const auto&) {
        ++after;
        return std::optional<agent::AfterToolCallOverride>{};
    };
    int turn = 0;
    cfg.streamFn = [&](const ai::Model&, const ai::Context&, const ai::StreamOptions&) {
        auto stream = ai::createAssistantMessageEventStream();
        ai::AssistantMessage msg;
        stream.push(ai::EvStart{msg});
        if (++turn == 1) {
            ai::ToolCall call;
            call.id = "read-1";
            call.name = "read";
            call.arguments = {{"path","sample"},{"offset",2}};
            if (invalid) call.arguments.erase("path");
            msg.content = {call};
            msg.stopReason = ai::StopReason::ToolUse;
        } else {
            msg.content = {ai::TextContent{"done", {}}};
            msg.stopReason = ai::StopReason::Stop;
        }
        stream.push(ai::EvDone{msg.stopReason, msg});
        return stream;
    };
    coding_agent::CodingAgent app(w.root, cfg);
    app.agent().prompt("read").get();
    const auto state = app.agent().state();
    REQUIRE(state.messages.size() == 4);
    const auto& result = std::get<ai::ToolResultMessage>(state.messages.at(2));
    CHECK(result.toolCallId == "read-1");
    CHECK(result.isError == (deny || invalid));
    CHECK(before == (invalid ? 0 : 1));
    CHECK(after == (deny || invalid ? 0 : 1));
    const auto& value = std::get<ai::TextContent>(result.content.at(0)).text;
    if (deny) CHECK(value.find("declined") != std::string::npos);
    else if (!invalid) CHECK(value == "b\nc");
}

TEST_CASE("read matches pi text ranges and truncation") {
    Workspace w;
    fs::create_directory(w.root / "src");
    auto tool = coding_agent::createReadTool(w.root);
    const auto run = [&](Json args = Json::object()) {
        args["path"] = "src/中文.txt";
        return tool->execute({"1","read",args}, {}, {});
    };
    auto put = [&](const std::string& data) { w.put("src/中文.txt",data); };
    put("one\r\n二\r\nthree\n");
    auto page = run({{"offset",2},{"limit",1}});
    CHECK(text(page) == "二\r\n\n[2 more lines in file. Use offset=3 to continue.]");
    CHECK(page.details.at("nextOffset") == 3);
    CHECK(page.details.at("startLine") == 2);
    put("abc\n");
    CHECK(text(run()) == "abc\n");
    CHECK(text(run({{"offset",2}})).empty());
    CHECK_THROWS_WITH(run({{"offset",3}}), "Offset 3 is beyond end of file (2 lines total)");
    put("");
    CHECK(text(run()).empty());
    std::string lines;
    for (int i=0; i<2001; ++i) lines += "x\n";
    put(lines);
    CHECK(text(run()) == lines.substr(0,3999) +
        "\n\n[Showing lines 1-2000 of 2002. Use offset=2001 to continue.]");
    CHECK(text(run({{"offset",2001}})) == "x\n");
    std::string wide;
    for (int i=0; i<18000; ++i) wide += "中";
    put("a\n" + wide);
    CHECK(text(run()) == "a\n\n[Showing lines 1-1 of 2 (50.0KB limit). Use offset=2 to continue.]");
    CHECK(run({{"offset",2}}).details.at("firstLineExceedsLimit") == true);
    put(std::string(51200,'a'));
    CHECK(text(run()).size() == 51200);
}

TEST_CASE("read rejects invalid arguments, unsafe paths, binary and cancelled work") {
    Workspace w;
    CHECK_THROWS(coding_agent::createReadTool({}));
    auto tool = coding_agent::createReadTool(w.root);
    auto run = [&](Json args) { return tool->execute({"2","read",args}, {}, {}); };
    w.put("f","ok");
    for (const auto& path : std::vector<std::string>{"","..","../f","sub/../f",
             (w.root / "f").u8string(),"C:/f","f:stream",std::string("f\0x",3),"missing"}) {
        CHECK_THROWS_AS(run({{"path",path}}),agent::AgentToolError);
    }
    for (const Json& value : std::vector<Json>{0,-1,1.1,"1",nullptr,true,UINT64_MAX}) {
        CHECK_THROWS_AS(run({{"path","f"},{"offset",value}}),agent::AgentToolError);
        CHECK_THROWS_AS(run({{"path","f"},{"limit",value}}),agent::AgentToolError);
    }
    ai::CancellationToken token;
    token.request();
    CHECK_THROWS_AS(tool->execute({"3","read",{{"path","f"}}},token,{}),agent::AgentToolError);
    fs::create_directory(w.root/"folder");
    CHECK_THROWS(run({{"path","folder"}}));
#ifndef _WIN32
    fs::create_symlink(w.root/"f",w.root/"sym");
    fs::create_directory_symlink(w.root,w.root/"dir");
    CHECK_THROWS(run({{"path","sym"}}));
    CHECK_THROWS(run({{"path","dir/f"}}));
#endif
    w.put("bin",std::string("a\0b",3));
    CHECK_THROWS(run({{"path","bin"}}));
    w.put("bin",std::string(1,static_cast<char>(0xff)));
    CHECK_THROWS(run({{"path","bin"}}));
    w.put("bin",std::string(1024*1024+1,'x'));
    CHECK_THROWS(run({{"path","bin"}}));
    fs::create_hard_link(w.root/"f",w.root/"hard");
    CHECK_THROWS(run({{"path","hard"}}));
}
} // namespace
