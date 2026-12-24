#include <pi/coding-agent/system_prompt.hpp>
#include <pi/coding-agent/tools.hpp>

#include <iostream>

int main() {
    using namespace pi::coding_agent;
    using Json = nlohmann::json;
    const auto cwd = std::filesystem::current_path();
    const auto deny = [](const auto&, const auto&) { return false; };
    const auto cases = Json::parse(std::cin);
    for (const auto& item : cases) {
        pi::agent::AgentLoopConfig cfg;
        for (const auto& name : item.at("tools")) {
            if (name == "read") cfg.tools.push_back(createReadTool(cwd));
            else if (name == "edit") cfg.tools.push_back(createEditTool(cwd, deny));
            else if (name == "bash") cfg.tools.push_back(createBashTool(cwd, deny));
            else if (name == "write") cfg.tools.push_back(createWriteTool(cwd, deny));
            else return 2;
        }
        if (item.contains("custom")) cfg.systemPrompt = item.at("custom").get<std::string>();
        SystemPromptOptions options;
        options.guidelines = item.value("rules", std::vector<std::string>{});
        options.append = item.value("append", "");
        options.loadProjectInstructions = item.value("project", false);
        std::cout << Json(buildSystemPrompt(cwd, cfg, options)).dump() << '\n';
    }
}
