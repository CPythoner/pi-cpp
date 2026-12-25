#include <pi/coding-agent/session.hpp>
#include <pi/coding-agent/config.hpp>
#include <pi/coding-agent/coding_agent.hpp>

#include <iostream>

int main(int argc, char** argv) {
    using namespace pi::coding_agent;
    using Json = nlohmann::json;
    try {
        std::optional<ModelSelection> selection;
        if (argc == 4)
            selection = ModelSelection{argv[2], argv[3]};
        else if (argc != 2)
            return 2;
        auto cfg = loadModelConfig(".", selection);
        const auto& m = cfg.model;
        if (std::string(argv[1]) == "inspect") {
            Json inputs = Json::array();
            for (auto kind : m.input)
                inputs.push_back(kind == pi::ai::ModelInput::Text ? "text" : "image");
            std::cout << Json{{"provider", m.provider},
                              {"id", m.id},
                              {"api", m.api},
                              {"name", m.name},
                              {"baseUrl", m.baseUrl},
                              {"reasoning", m.reasoning},
                              {"input", inputs},
                              {"cost", {{"input", m.cost.input}, {"output", m.cost.output},
                                        {"cacheRead", m.cost.cacheRead}, {"cacheWrite", m.cost.cacheWrite}}},
                              {"contextWindow", m.contextWindow},
                              {"maxTokens", m.maxTokens}}
                             .dump();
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
