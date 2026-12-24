#include <pi/coding-agent/tools.hpp>

#include <fstream>
#include <iostream>
#include <string>
#include <variant>

int main() {
    // The caller supplies a fresh, disposable working directory.
    if (!std::filesystem::create_directory("fixtures")) return 2;
    auto tool = pi::coding_agent::createReadTool("fixtures");
    using Json = nlohmann::json;
    std::string line;
    while (std::getline(std::cin, line)) {
        const auto input = Json::parse(line);
        std::ofstream file("fixtures/example.txt", std::ios::binary);
        file.exceptions(std::ios::badbit | std::ios::failbit);
        file << input.at(0).get<std::string>();
        file.close();
        auto args = input.at(1);
        args["path"] = "example.txt";
        try {
            const auto value = tool->execute({"test", "read", args}, {}, {});
            const auto& text = std::get<pi::ai::TextContent>(value.content.at(0)).text;
            std::cout << Json{{"text", text}}.dump() << '\n';
        } catch (const pi::agent::AgentToolError& e) {
            std::cout << Json{{"error", e.what()}}.dump() << '\n';
        }
    }
    return std::cin.bad() ? 1 : 0;
}
