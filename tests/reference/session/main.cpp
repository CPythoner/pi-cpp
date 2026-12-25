#include <pi/coding-agent/session.hpp>

#include <fstream>
#include <iostream>

using namespace pi::coding_agent;
using Json = nlohmann::json;

int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "write") {
        auto store = SessionStore::create("cpp.jsonl", ".", "s01-cpp");
        store.appendMessage(pi::ai::UserMessage{"你好", 1});
        pi::ai::AssistantMessage reply;
        reply.provider = "fixture";
        reply.api = "openai-completions";
        reply.model = "sample";
        reply.content = {pi::ai::TextContent{"ok", {}}};
        reply.timestamp = 2;
        store.appendMessage(reply);
        store.append({{"type", "session_info"}, {"name", "test"}});
        return 0;
    }
    if (argc == 3 && std::string(argv[1]) == "append") {
        auto store = SessionStore::open(argv[2], ".");
        store.appendMessage(pi::ai::UserMessage{"next", 3});
        return 0;
    }
    Json files;
    std::cin >> files;
    if (argc == 2 && std::string(argv[1]) == "scan") {
        for (const auto& file : files) {
            Json rows = Json::array();
            const auto result = scanSessionFile(file.get<std::string>(), [&](const SessionEntry& entry) {
                rows.push_back(entry.wire);
            });
            if (rows.size() != result.entryCount) return 1;
            std::cout << Json{{"header", result.header.wire}, {"rows", rows}}.dump() << '\n';
        }
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "stats") {
        for (const auto& item : files) {
            const auto store = SessionStore::open(item.at("file").get<std::string>(), ".");
            pi::agent::AgentState state;
            state.messages = store.document().context().messages;
            state.model.contextWindow = item.at("window").get<std::int64_t>();
            const auto stats = getSessionStats(state, &store);
            const auto& t = stats.tokens;
            Json result{{"sessionId", stats.sessionId}, {"sessionFile", stats.sessionFile.u8string()},
                        {"userMessages", stats.userMessages}, {"assistantMessages", stats.assistantMessages},
                        {"toolCalls", stats.toolCalls}, {"toolResults", stats.toolResults},
                        {"totalMessages", stats.totalMessages}, {"cost", stats.cost},
                        {"tokens", {{"input", t.input}, {"output", t.output}, {"cacheRead", t.cacheRead},
                                    {"cacheWrite", t.cacheWrite}, {"total", t.total}}}};
            if (const auto& ctx = stats.contextUsage) {
                result["contextUsage"] = {{"contextWindow", ctx->contextWindow},
                                          {"tokens", ctx->tokens ? Json(*ctx->tokens) : Json(nullptr)},
                                          {"percent", ctx->percent ? Json(*ctx->percent) : Json(nullptr)}};
            }
            std::cout << result.dump() << '\n';
        }
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "auto") {
        pi::ai::Model model;
        model.provider = "fixture";
        model.id = "sample";
        model.contextWindow = 100;
        CompactionOptions options;
        options.reserveTokens = 20;
        options.keepRecentTokens = 1;
        for (const auto& file : files) {
            const auto store = SessionStore::open(file.get<std::string>(), ".");
            const auto action = autoCompactionAction(store.document(), model, AutoCompactionPhase::AfterTurn, options);
            using A = AutoCompactionAction;
            std::cout << Json(action == A::None ? "none" : action == A::Threshold ? "threshold"
                              : action == A::Overflow ? "overflow" : "retry").dump() << '\n';
        }
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "compact") {
        for (const auto& item : files) {
            auto store = SessionStore::open(item.at("file").get<std::string>(), ".");
            const auto& doc = store.document();
            const auto plan = prepareCompaction(doc, item.at("keep").get<std::size_t>());
            if (!plan) {
                std::cout << "null\n";
                continue;
            }
            store.appendCompaction({doc.header.wire.at("id"), doc.entries.at(*doc.leaf).wire.at("id"),
                                    "checkpoint", plan->firstKeptEntryId, plan->tokensBefore,
                                    {{"source", "fixture"}}, false});
            auto row = doc.entries.back().wire;
            row.erase("id");
            row.erase("timestamp");
            Json messages = sessionToLlm(doc.context().messages);
            messages.front()["timestamp"] = 0;
            std::cout << Json{{"row", row}, {"messages", messages}, {"history", plan->history.size()},
                              {"prefix", plan->turnPrefix.size()}}.dump() << '\n';
        }
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "navigate") {
        for (const auto& item : files) {
            auto store = SessionStore::open(item.at("file").get<std::string>(), ".");
            const auto target = item.at("target").get<std::string>();
            const auto& doc = store.document();
            Json lost = Json::array();
            for (auto i : doc.abandoned(target)) lost.push_back(doc.entries[i].wire.at("id"));
            auto ctx = store.navigate(target, BranchSummary{"notes", {{"source", "test"}}, false});
            auto summary = doc.entries.back().wire;
            summary.erase("id");
            summary.erase("timestamp");
            Json messages = sessionToLlm(ctx.messages);
            messages.back()["timestamp"] = 0;
            std::cout << Json{{"lost", lost}, {"summary", summary}, {"messages", messages}}.dump() << '\n';
        }
        return 0;
    }
    for (const auto& file : files) {
        std::ifstream input(file.get<std::string>(), std::ios::binary);
        auto doc = parseSession({std::istreambuf_iterator<char>(input), {}});
        Json out{{"jsonl", doc.dump()}};
        if (doc.skippedLines.empty()) {
            auto branch = [&](const std::optional<std::string>& id) {
                Json ids = Json::array();
                for (auto index : doc.branch(id)) ids.push_back(doc.entries[index].wire.at("id"));
                out["branches"].push_back(std::move(ids));
            };
            branch(std::nullopt);
            for (const auto& entry : doc.entries) branch(entry.wire.at("id").get<std::string>());
            branch("missing");
            out["tree"] = Json::array();
            for (const auto& node : doc.tree()) {
                Json label = nullptr, stamp = nullptr;
                if (node.labelIndex) {
                    const auto& row = doc.entries[*node.labelIndex].wire;
                    label = row.at("label");
                    stamp = row.at("timestamp");
                }
                out["tree"].push_back({doc.entries[node.index].wire.at("id"), node.depth, label, stamp});
            }
            auto context = doc.context();
            out["thinkingLevel"] = context.thinkingLevel;
            out["model"] = nullptr;
            if (context.model)
                out["model"] = {{"provider", context.model->provider}, {"modelId", context.model->model}};
            out["llm"] = sessionToLlm(context.messages);
        }
        std::cout << out.dump() << '\n';
    }
}
