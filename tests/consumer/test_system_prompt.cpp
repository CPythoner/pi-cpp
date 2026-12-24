#include <pi/coding-agent/coding_agent.hpp>
#include <pi/coding-agent/system_prompt.hpp>
#include <pi/coding-agent/tools.hpp>
#include <doctest/doctest.h>

#include <chrono>
#include <fstream>

namespace {
using namespace pi;
using namespace pi::coding_agent;
namespace fs = std::filesystem;

struct Project {
    fs::path base =
        fs::temp_directory_path() /
        ("picpp-prompt-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::path root = base / fs::u8path("project 中文");
    Project() {
        if (!fs::create_directory(base)) throw std::runtime_error("fixture exists");
        fs::create_directory(root);
    }
    ~Project() {
        std::error_code error;
        fs::remove_all(base, error);
    }
    void put(const fs::path& file, const std::string& text) {
        std::ofstream out(file, std::ios::binary);
        out.exceptions(std::ios::failbit | std::ios::badbit);
        out << text;
    }
};

TEST_CASE("prompt follows registered tools and stable guideline order") {
    Project p;
    agent::AgentLoopConfig cfg;
    auto empty = buildSystemPrompt(p.root, cfg);
    CHECK(empty.find("Available tools:\n(none)") != std::string::npos);
    CHECK_THROWS_AS(buildSystemPrompt({}, cfg), std::invalid_argument);
    SystemPromptOptions opts;
    opts.guidelines = {"  inspect first ", "inspect first", "  ", "Be concise in your responses"};
    cfg.tools = {createReadTool(p.root)};
    auto text = buildSystemPrompt(p.root, cfg, opts);
    CHECK(text.find("- read: Read file contents") != std::string::npos);
    CHECK(text.find("bash") == std::string::npos);
    CHECK(text.find("- write:") == std::string::npos);
    CHECK(text.find("- inspect first\n- Be concise in your responses\n- Show file paths") !=
          std::string::npos);
    CHECK(text.find("inspect first") == text.rfind("inspect first"));
    auto date = text.find("Current date: ");
    REQUIRE(date != std::string::npos);
    CHECK(text.substr(date + 14, 10).at(4) == '-');
    auto cwd = "\nCurrent working directory: " + fs::canonical(p.root).generic_u8string();
    CHECK(text.substr(text.size() - cwd.size()) == cwd);
    cfg.tools.push_back(nullptr);
    CHECK_THROWS_AS(buildSystemPrompt(p.root, cfg), std::invalid_argument);
}

TEST_CASE("context is opt-in, root-scoped and present with a custom prompt") {
    Project p;
    agent::AgentLoopConfig cfg;
    cfg.systemPrompt = "host";
    SystemPromptOptions opts;
    opts.append = "append";
    p.put(p.base / "AGENTS.md", "parent-secret");
    p.put(p.root / "CLAUDE.md", "unselected");
    opts.loadProjectInstructions = true;
    CHECK(buildSystemPrompt(p.root, cfg, opts).find("host\n\nappend\nCurrent date: ") == 0);
    p.put(p.root / "AGENTS.MD", "fallback");
    CHECK(buildSystemPrompt(p.root, cfg, opts).find("fallback") != std::string::npos);
    p.put(p.root / "AGENTS.md", "root rules");
    auto text = buildSystemPrompt(p.root, cfg, opts);
    CHECK(text.find("host\n\nappend\n\n<project_context>") == 0);
    CHECK(text.find("parent-secret") == std::string::npos);
    CHECK(text.find("fallback") == std::string::npos);
    CHECK(text.find("AGENTS.md\">\nroot rules\n</project_instructions>") != std::string::npos);
    CHECK(buildSystemPrompt(p.root, cfg).find("root rules") == std::string::npos);
}

TEST_CASE("invalid instructions never fall through to another file") {
    Project p;
    SystemPromptOptions opts;
    opts.loadProjectInstructions = true;
    auto file = p.root / "AGENTS.md";
    SUBCASE("NUL") { p.put(file, std::string("a\0b", 3)); }
    SUBCASE("bad utf8") { p.put(file, "\xff"); }
    SUBCASE("oversized") { p.put(file, std::string(1024 * 1024 + 1, 'a')); }
    SUBCASE("directory") { fs::create_directory(file); }
    SUBCASE("hard link") {
        p.put(p.base / "outside", "private");
        fs::create_hard_link(p.base / "outside", file);
    }
#ifndef _WIN32
    SUBCASE("symlink") {
        p.put(p.base / "outside", "private");
        fs::create_symlink(p.base / "outside", file);
    }
#endif
    CHECK_THROWS_AS(buildSystemPrompt(p.root, {}, opts), agent::AgentToolError);
    CHECK_NOTHROW(buildSystemPrompt(p.root, {}));
}

TEST_CASE("CodingAgent sends a snapshot without changing existing host prompts or approving writes") {
    Project p;
    p.put(p.root / "AGENTS.md", "snapshot");
    agent::AgentLoopConfig cfg;
    cfg.model.api = "openai-completions";
    cfg.model.id = "scripted";
    cfg.model.provider = "consumer";
    int approvals = 0;
    cfg.tools = {createWriteTool(p.root, [&](const auto&, const auto&) {
        ++approvals;
        return false;
    })};
    ai::Context seen;
    cfg.streamFn = [&](const auto&, const ai::Context& context, const auto&) {
        seen = context;
        auto stream = ai::createAssistantMessageEventStream();
        ai::AssistantMessage msg;
        stream.push(ai::EvStart{msg});
        msg.content = {ai::TextContent{"done", {}}};
        msg.stopReason = ai::StopReason::Stop;
        stream.push(ai::EvDone{msg.stopReason, msg});
        return stream;
    };
    cfg.systemPrompt = "original";
    CodingAgent legacy(p.root, cfg);
    legacy.agent().prompt("hello").get();
    REQUIRE(seen.systemPrompt);
    CHECK(*seen.systemPrompt == "original");
    cfg.systemPrompt.reset();
    SystemPromptOptions options;
    options.loadProjectInstructions = true;
    CodingAgent app(p.root, cfg, {}, options);
    p.put(p.root / "AGENTS.md", "later");
    app.agent().prompt("hello").get();
    REQUIRE(seen.systemPrompt);
    CHECK(seen.tools.size() == 2);
    CHECK(seen.systemPrompt->find("- write:") < seen.systemPrompt->find("- read:"));
    CHECK(seen.systemPrompt->find("snapshot") != std::string::npos);
    CHECK(seen.systemPrompt->find("later") == std::string::npos);
    CHECK(approvals == 0);
}
} // namespace
