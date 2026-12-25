#include <pi/coding-agent/coding_agent.hpp>
#include <pi/coding-agent/model_catalog.hpp>
#include <pi/coding-agent/session.hpp>
#include <pi/coding-agent/tools.hpp>

#include <iostream>

int main(int argc, char** argv) {
    using namespace pi;
    using namespace pi::coding_agent;
    using Json = nlohmann::json;
    if (argc != 2) return 2;
    const auto* builtin = findBuiltinModel("deepseek", "deepseek-v4-flash");
    if (!builtin || builtin->model.contextWindow != 1000000) return 1;
    auto cfg = loadModelConfig("../config", ModelSelection{"local", "group/fast"});
    cfg.convertToLlm = sessionToLlm;
    cfg.toolExecution = agent::ToolExecutionMode::Sequential;

    // Only approve the exact mutations and command in the offline fixture.
    auto approve = [](const FileChange& change, const ai::CancellationToken&) {
        if (change.path != "proof.txt") return false;
        const auto& args = change.call.args;
        if (change.call.toolName == "write") return change.creating && args.at("content") == "before\n";
        const Json expected = Json::array({{{"oldText", "before"}, {"newText", "after"}}});
        return !change.creating && args.at("edits") == expected;
    };
    BashOptions bash;
    bash.shellPath = std::filesystem::u8path(argv[1]);
    cfg.tools = {createWriteTool(".", approve), createEditTool(".", approve),
                 createBashTool(".", [](const BashRequest& r, const ai::CancellationToken&) {
                     return r.call.args.at("command") == R"cmd(test "$(cat proof.txt)" = after && printf verified)cmd";
                 }, bash)};
    auto session = SessionStore::inMemory(".", "consumer");
    session.appendModelChange(cfg.model);
    CodingAgent app(".", cfg, {}, SystemPromptOptions{});
    app.agent().prompt("work").get();
    auto state = app.agent().state();
    if (state.errorMessage) return 1;
    for (const auto& message : state.messages) session.appendMessage(message);
    session.saveAs("../sdk.jsonl", "consumer");
    const auto scan = scanSessionFile("../sdk.jsonl", [](const SessionEntry&) {});
    if (!scan.skippedLines.empty() || scan.entryCount != state.messages.size() + 1) return 1;
    auto found = SessionStore::find("..", ".", "consumer");
    if (!found || found->document().branch().size() != state.messages.size() + 1) return 1;
    const auto tree = found->document().tree();
    if (tree.size() != state.messages.size() + 1 || tree.size() < 2) return 1;
    const auto id = found->document().entries[tree[1].index].wire.at("id").get<std::string>();
    if (!found->forkBefore(id, "child").document().context().messages.empty()) return 1;
    if (autoCompactionAction(found->document(), cfg.model, AutoCompactionPhase::BeforePrompt)
        != AutoCompactionAction::None) return 1;
    const auto stats = getSessionStats(state, &*found);
    if (stats.sessionId != "consumer" || stats.totalMessages != state.messages.size() ||
        !stats.contextUsage || !stats.contextUsage->tokens || stats.toolCalls == 0) return 1;
    auto plan = prepareCompaction(found->document(), 1);
    if (!plan || plan->firstKeptEntryId.empty()) return 1;
    auto branch = *found;
    if (branch.document().abandoned(id).empty() || !branch.navigate(id).messages.empty()) return 1;
    auto history = found->document().context();
    const auto& reply = std::get<ai::AssistantMessage>(history.messages.back());
    std::cout << std::get<ai::TextContent>(reply.content.at(0)).text << '\n';
}
