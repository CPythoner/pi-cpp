#include <pi/coding-agent/model_catalog.hpp>
#include <pi/coding-agent/session.hpp>
#include <pi/coding-agent/config.hpp>
#include <pi/coding-agent/coding_agent.hpp>

#include <iostream>

nlohmann::json metadata(const pi::ai::Model& m) {
    auto inputs = nlohmann::json::array();
    for (auto kind : m.input)
        inputs.push_back(kind == pi::ai::ModelInput::Text ? "text" : "image");
    return {{"provider", m.provider}, {"id", m.id}, {"api", m.api}, {"name", m.name},
            {"baseUrl", m.baseUrl}, {"reasoning", m.reasoning}, {"input", inputs},
            {"cost", {{"input", m.cost.input}, {"output", m.cost.output},
                      {"cacheRead", m.cost.cacheRead}, {"cacheWrite", m.cost.cacheWrite}}},
            {"contextWindow", m.contextWindow}, {"maxTokens", m.maxTokens}};
}

int main(int argc, char** argv) {
    using namespace pi::coding_agent;
    using Json = nlohmann::json;
    try {
        if (argc == 2 && std::string(argv[1]) == "catalog") {
            for (const auto& row : builtinModels()) {
                auto data = metadata(row.model);
                if (!row.model.headers.empty()) data["headers"] = row.model.headers;
                if (!row.compat.is_null()) data["compat"] = row.compat;
                if (!row.thinkingLevelMap.is_null()) data["thinkingLevelMap"] = row.thinkingLevelMap;
                std::cout << data.dump() << '\n';
            }
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "switch") {
            auto store = SessionStore::create("switch.jsonl", ".", "switch-test");
            auto initial = loadModelConfig(".");
            CodingAgent app(".", initial);
            auto& runtime = app.agent();
            auto record = [&](const pi::ai::Model& m) { store.appendModelChange(m); };
            record(initial.model);
            std::size_t saved = 0;
            auto ask = [&](const char* prompt) {
                runtime.prompt(prompt).get();
                const auto state = runtime.state();
                if (state.errorMessage) throw std::runtime_error(*state.errorMessage);
                for (; saved < state.messages.size(); ++saved) store.appendMessage(state.messages[saved]);
            };
            ask("first");
            auto other = loadModelConfig(".", ModelSelection{"other", "group/fast"});
            runtime.switchModel(other, record);
            ask("second");
            runtime.switchModel(initial, record);
            ask("third");
            runtime.switchModel(other, record);
            return 0;
        }
        std::optional<ModelSelection> selection;
        if (argc == 4)
            selection = ModelSelection{argv[2], argv[3]};
        else if (argc != 2)
            return 2;
        auto cfg = loadModelConfig(".", selection);
        const auto& m = cfg.model;
        if (std::string(argv[1]) == "inspect") {
            std::cout << metadata(m).dump();
            return 0;
        }
        if (std::string(argv[1]) != "request") return 2;
        cfg.timeout = std::chrono::seconds(5);
        CodingAgent app(".", cfg);
        Json events = Json::array();
        app.agent().subscribe([&](const auto& event) { events.push_back(event); });
        app.agent().prompt("ping").get();
        const auto state = app.agent().state();
        auto store = SessionStore::create("request.jsonl", ".", "http");
        store.appendModelChange(cfg.model);
        for (const auto& message : state.messages)
            store.appendMessage(message);
        std::cout << Json{{"events", events},
                          {"messages", state.messages},
                          {"error", state.errorMessage.value_or("")}}
                         .dump();
    } catch (const std::exception& error) {
        std::cout << Json{{"error", error.what()}}.dump();
        return 1;
    }
}
