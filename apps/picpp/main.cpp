#include "cli.hpp"
#include "version.h"

#include <algorithm>
#include <iostream>
#include <set>
#include <sstream>
#include <stdexcept>

namespace picpp {
namespace {
void help() {
    std::cout << "picpp v" << PICPP_VERSION << R"(
Usage:
  picpp [options]             Interactive on terminals, print on pipes
  picpp -p [options] [--] "prompt" ["next prompt" ...]
  picpp --mode json [options] "prompt"
  picpp --help | --version

  -p, --print                Print the last answer and exit
  --mode text|json           Final text or session header and live JSONL events
  --config-dir DIR           Trusted models.json and optional settings.json
                             (PICPP_CONFIG_DIR or ~/.picpp)
  --model ID                 Exact id or provider/id
  --provider NAME            Treat --model as a literal id under NAME
  --session FILE             Create or continue a private v3 JSONL file
  --continue                 Continue the latest workspace session or create one
  --resume ID                Resume a workspace session by exact header ID
  --restore-model            Use the saved model from an existing session (requires trusted config)
  --session-dir DIR          Discovery and /save directory (default: CONFIG/sessions)
  --no-auto-compact          Disable automatic REPL summaries and overflow recovery
  --no-session               Keep history in memory and disable /save, /tree, /fork, /compact
  --project-instructions     Send the current directory's AGENTS.md to the model
  -t, --tools LIST           Comma-separated read,write,edit,bash (default read)
  --no-tools                 Disable all tools
  --bash-path FILE           Absolute Bash executable for the bash tool
  --approve-stdin            Reserve stdin for per-call approvals (prompts in argv)

Interactive commands: /help, /model [ID], /session, /new, /clear, /save [FILE], /tree [ID [--summarize]], /fork ID, /compact [FOCUS], /exit.
Ctrl+C cancels the current turn.
The workspace is the current directory. Piped input prefixes the first prompt.
File changes and Bash require a separate yes on a terminal or approval stdin.
Bash runs as your user and can access files outside the workspace.
)";
}

struct Usage : std::runtime_error {
    using std::runtime_error::runtime_error;
};

std::vector<std::string> toolList(const std::string& text) {
    std::vector<std::string> tools;
    std::istringstream input(text);
    std::string name;
    while (std::getline(input, name, ',')) {
        name.erase(0, name.find_first_not_of(" \t"));
        name.erase(name.find_last_not_of(" \t") + 1);
        if (name != "read" && name != "write" && name != "edit" && name != "bash")
            throw Usage("expected read, write, edit or bash");
        if (std::find(tools.begin(), tools.end(), name) != tools.end()) throw Usage("duplicate tool");
        tools.push_back(name);
    }
    if (tools.empty() || text.back() == ',') throw Usage("empty tool name");
    return tools;
}

Options parse(const std::vector<std::string>& args) {
    Options options;
    std::set<std::string> seen;
    bool literal = false;
    for (std::size_t i = 0; i < args.size(); ++i) {
        auto arg = args[i];
        if (literal || arg.empty() || arg.front() != '-') {
            options.prompts.push_back(arg);
            continue;
        }
        if (arg == "--") {
            literal = true;
            continue;
        }
        if (arg == "-p") arg = "--print";
        if (arg == "-t") arg = "--tools";
        if (!seen.insert(arg).second) throw Usage("duplicate option");
        auto value = [&]() -> const std::string& {
            if (++i >= args.size() || args[i].empty() || args[i].front() == '-')
                throw Usage("missing value for " + arg);
            return args[i];
        };
        if (arg == "--print") continue;
        if (arg == "--mode") {
            const auto& mode = value();
            if (mode != "text" && mode != "json") throw Usage("expected --mode text or json");
            options.json = mode == "json";
        } else if (arg == "--model")
            options.model = value();
        else if (arg == "--provider")
            options.provider = value();
        else if (arg == "--config-dir")
            options.config = std::filesystem::u8path(value());
        else if (arg == "--session")
            options.session = std::filesystem::u8path(value());
        else if (arg == "--session-dir")
            options.sessionDir = std::filesystem::u8path(value());
        else if (arg == "--continue")
            options.continueRecent = true;
        else if (arg == "--restore-model")
            options.restoreModel = true;
        else if (arg == "--resume")
            options.resume = value();
        else if (arg == "--no-auto-compact")
            options.autoCompact = false;
        else if (arg == "--no-session")
            options.noSession = true;
        else if (arg == "--project-instructions")
            options.projectInstructions = true;
        else if (arg == "--tools")
            options.tools = toolList(value());
        else if (arg == "--no-tools")
            options.tools.clear();
        else if (arg == "--approve-stdin")
            options.approvalInput = true;
        else if (arg == "--bash-path")
            options.bash = std::filesystem::u8path(value());
        else
            throw Usage("unknown option");
    }
    options.repl = !seen.count("--print") && !seen.count("--mode") && !options.approvalInput &&
                   terminalInput() && terminalOutput();
    if (!options.provider.empty() && options.model.empty()) throw Usage("--provider requires --model");
    if (options.restoreModel && (!options.model.empty() ||
        (options.session.empty() && options.resume.empty() && !options.continueRecent)))
        throw Usage("--restore-model requires --session, --resume or --continue and conflicts with --model");
    if (seen.count("--session") + seen.count("--no-session") + seen.count("--continue") +
            seen.count("--resume") > 1 ||
        (options.noSession && !options.sessionDir.empty()))
        throw Usage("conflicting session options");
    if (seen.count("--tools") && seen.count("--no-tools")) throw Usage("conflicting tool options");
    if (!options.bash.empty() &&
        (!options.bash.is_absolute() ||
         std::find(options.tools.begin(), options.tools.end(), "bash") == options.tools.end()))
        throw Usage("--bash-path requires an absolute path and an enabled bash tool");
    if (!options.approvalInput && !terminalInput()) {
        auto input = readPrompt();
        if (!input.empty()) {
            if (options.prompts.empty())
                options.prompts.push_back(input);
            else
                options.prompts.front().insert(0, input);
        }
    }
    if (options.prompts.empty() && !options.repl && !args.empty()) throw Usage("missing prompt");
    for (const auto& prompt : options.prompts)
        if (prompt.find_first_not_of(" \t\r\n") == std::string::npos ||
            prompt.find('\0') != std::string::npos)
            throw Usage("expected non-empty text prompt");
    return options;
}

int run(const std::vector<std::string>& args) {
    try {
        setupTerminal();
        if (args.size() == 1 && (args[0] == "--help" || args[0] == "-h")) {
            help();
            return 0;
        }
        if (args.size() == 1 && (args[0] == "--version" || args[0] == "-v")) {
            std::cout << "picpp v" << PICPP_VERSION << '\n';
            return 0;
        }
        auto options = parse(args);
        if (interrupted()) return interrupted();
        if (!options.repl && options.prompts.empty()) {
            help();
            return 0;
        }
        if (options.config.empty()) options.config = defaultConfig();
        if (interrupted()) return interrupted();
        return runSession(options);
    } catch (const Usage& e) {
        if (interrupted()) return interrupted();
        std::cerr << "picpp: " << e.what() << ". See picpp --help.\n";
        return 2;
    } catch (const std::exception& e) {
        if (interrupted()) return interrupted();
        std::cerr << "picpp: " << e.what() << '\n';
        return 1;
    }
}
} // namespace
} // namespace picpp

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i)
        args.push_back(std::filesystem::path(argv[i]).u8string());
    return picpp::run(args);
}
#else
int main(int argc, char** argv) { return picpp::run({argv + 1, argv + argc}); }
#endif
