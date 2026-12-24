#include <pi/coding-agent/tools.hpp>

#include <iostream>
#include <string>
#include <variant>
#include <vector>

int main() {
    using Json = nlohmann::json;
    using namespace pi::coding_agent;

    if (!std::filesystem::create_directory("fixture")) return 2;
    const auto write = createWriteTool("fixture", [](const auto&, const auto&) { return true; });
    const auto read = createReadTool("fixture");
    const auto edit = createEditTool("fixture", [](const auto&, const auto&) { return true; });
    write->execute({"1", "write", {{"path", "note"}, {"content", "before"}}}, {}, {});
    const auto value = read->execute({"2", "read", {{"path", "note"}}}, {}, {});
    const auto original = std::get<pi::ai::TextContent>(value.content.at(0)).text;
    edit->execute({"3", "edit", {{"path", "note"}, {"oldText", original}, {"newText", "after"}}}, {}, {});

    // Only built-in test commands can be approved. No stdin or argv commands.
    const std::vector<std::string> commands{
        "test \"$(cat note)\" = after && printf verified", ":", "printf plain", "printf '中文\\n'",
        "printf 'one\\ntwo\\n'", "printf 'carriage\\r\\n'", "printf 'stderr' >&2", "exit 9",
        "printf error >&2; exit 7", "printf '%051200d' 0", "printf '%051201d' 0",
        "printf '%070000d' 0; printf '尾'", "for ((i=1;i<=2000;++i)); do echo $i; done",
        "for ((i=1;i<=2002;++i)); do echo $i; done", "sleep 2"};
    for (const auto& command : commands) {
        Json args = {{"command", command}};
        if (command == "sleep 2") args["timeout"] = 0.3;
        const auto tool = createBashTool("fixture", [&](const BashRequest& req, const auto&) {
            return req.call.args == args;
        });
        Json item = {{"args", args}};
        try {
            const auto result = tool->execute({"4", "bash", args}, {}, {});
            item["text"] = std::get<pi::ai::TextContent>(result.content.at(0)).text;
            item["details"] = result.details;
        } catch (const pi::agent::AgentToolError& e) {
            item["error"] = e.what();
        }
        std::cout << item.dump() << '\n';
    }
}
