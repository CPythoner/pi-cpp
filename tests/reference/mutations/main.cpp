#include <pi/coding-agent/tools.hpp>

#include <iostream>
#include <string>

int main() {
    using namespace pi::coding_agent;
    using Json = nlohmann::json;
    // The driver runs in a disposable directory, one fresh workspace per case.
    auto allow = [](const FileChange&, const pi::ai::CancellationToken&) { return true; };
    std::string line;
    int index = 0;
    while (std::getline(std::cin, line)) {
        const auto input = Json::parse(line);
        const auto root = std::to_string(++index);
        if (!std::filesystem::create_directory(root)) return 2;
        const auto write = createWriteTool(root, allow);
        const auto edit = createEditTool(root, allow);
        Json results = Json::array();
        for (const auto& step : input) {
            const auto& tool = step.at(0) == "write" ? write : edit;
            auto args = step.at(1);
            args["path"] = "src/file.txt";
            try {
                tool->execute({"test", tool->name(), args}, {}, {});
                results.push_back(true);
            } catch (const pi::agent::AgentToolError&) {
                results.push_back(false);
            }
        }
        std::cout << results.dump() << '\n';
    }
    return std::cin.bad() ? 1 : 0;
}
