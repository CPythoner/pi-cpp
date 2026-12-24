#include "cli.hpp"
#include "repl.hpp"

#include <pi/coding-agent/session.hpp>
#include <pi/coding-agent/system_prompt.hpp>
#include <pi/coding-agent/tools.hpp>

#include <chrono>
#include <future>
#include <random>
#include <stdexcept>

namespace picpp {
namespace {
using namespace pi;
using namespace pi::coding_agent;
using Json = nlohmann::json;
namespace fs = std::filesystem;

std::string sessionId() {
    std::random_device rng;
    return std::to_string(rng()) + "-" + std::to_string(rng()) + "-" + std::to_string(rng());
}

void addTools(const Options& options, const fs::path& root, agent::AgentLoopConfig& cfg) {
    const bool interactive = (terminalInput() && terminalOutput()) || options.approvalInput;
    cfg.toolExecution = agent::ToolExecutionMode::Sequential;
    auto file = [interactive, root](const FileChange& change, const ai::CancellationToken& token) {
        if (!interactive || interrupted() || token.requested()) return false;
        Json info = {{"tool", change.call.toolName},
                     {"id", change.call.toolCallId},
                     {"cwd", root.u8string()},
                     {"args", change.call.args},
                     {"creating", change.creating}};
        return approve(info.dump(-1, ' ', true) + "\n" + change.diff);
    };
    auto shell = [interactive](const BashRequest& request, const ai::CancellationToken& token) {
        if (!interactive || interrupted() || token.requested()) return false;
        Json info = {{"tool", "bash"},
                     {"id", request.call.toolCallId},
                     {"cwd", request.workspace.u8string()},
                     {"shell", request.shellPath.u8string()},
                     {"args", request.call.args},
                     {"timeoutMs", request.timeout.count()}};
        return approve(info.dump(-1, ' ', true) + "\n" + request.warning);
    };
    for (const auto& name : options.tools) {
        if (name == "read") cfg.tools.push_back(createReadTool(root));
        if (name == "write") cfg.tools.push_back(createWriteTool(root, file));
        if (name == "edit") cfg.tools.push_back(createEditTool(root, file));
        if (name == "bash") {
            BashOptions bash;
            bash.shellPath = options.bash;
            cfg.tools.push_back(createBashTool(root, shell, bash));
        }
    }
}

// pi's print mode subscribes to the session, one level above raw Agent events.
Json sessionEvent(const agent::AgentEvent& event) {
    Json result = event;
    if (std::holds_alternative<agent::EvAgentEnd>(event)) result["willRetry"] = false;
    if (std::holds_alternative<agent::EvMessageUpdate>(event)) {
        auto& update = result.at("assistantMessageEvent");
        if (update.contains("toolCall")) update.at("toolCall")["type"] = "toolCall";
        if (update.contains("partial")) update.at("partial")["role"] = "assistant";
    }
    return result;
}

void emitLine(const Json& value) { writeLine(value.dump()); }

void answer(const ai::AssistantMessage& message) {
    for (const auto& block : message.content)
        if (auto* text = std::get_if<ai::TextContent>(&block)) writeLine(text->text);
}

bool validInput(const std::string& input) {
    if (input.find('\0') != std::string::npos) return false;
    try {
        (void)Json(input).dump();
        return true;
    } catch (const Json::exception&) {
        return false;
    }
}
} // namespace

int runSession(const Options& options) {
    for (const auto& input : options.prompts) {
        if (!validInput(input)) throw std::runtime_error("prompt must be UTF-8");
    }
    const auto root = fs::current_path();
    std::optional<ModelSelection> selection;
    if (!options.model.empty()) selection = ModelSelection{options.provider, options.model};
    auto cfg = loadModelConfig(options.config, selection);
    addTools(options, root, cfg);
    SystemPromptOptions prompt;
    prompt.loadProjectInstructions = options.projectInstructions;
    cfg.systemPrompt = buildSystemPrompt(root, cfg, prompt);
    cfg.convertToLlm = sessionToLlm;

    std::optional<SessionStore> store;
    agent::AgentOptions initial;
    if (!options.session.empty()) {
        if (fs::exists(options.session))
            store = SessionStore::open(options.session, root);
        else
            store = SessionStore::create(options.session, root, sessionId());
        initial.initialMessages = store->document().context().messages;
        store->appendModelChange(cfg.model);
    }
    auto saved = initial.initialMessages.size();
    const auto model = cfg.model.provider + "/" + cfg.model.id;
    Repl repl(options.repl && terminalColor());
    bool outputFailed = false;
    agent::Agent runtime(std::move(cfg), std::move(initial));
    if (options.json) {
        if (store)
            emitLine(store->document().header.wire);
        else
            emitLine(makeSessionHeader(root, sessionId()).wire);
    }
    if (options.json || options.repl) {
        runtime.subscribe([&](const agent::AgentEvent& event) {
            if (outputFailed) return;
            try {
                if (options.repl)
                    repl.render(event);
                else
                    emitLine(sessionEvent(event));
            } catch (const std::exception&) {
                outputFailed = true;
                runtime.abort();
            }
        });
    }

    std::size_t i = 0;
    while (i < options.prompts.size() || options.repl) {
        if (interrupted()) return interrupted();
        std::string input;
        if (i < options.prompts.size()) {
            input = options.prompts[i++];
        } else {
            auto line = repl.next(model);
            if (!line) return interrupted();
            input = std::move(*line);
            if (!validInput(input)) {
                writeLine("Expected UTF-8 text.");
                continue;
            }
        }
        auto done = runtime.prompt(std::move(input));
        while (done.wait_for(std::chrono::milliseconds(25)) != std::future_status::ready) {
            if (interrupted()) {
                runtime.abort();
                break;
            }
        }
        done.get();
        const auto state = runtime.state();
        if (store) {
            for (; saved < state.messages.size(); ++saved)
                store->appendMessage(state.messages[saved]);
        }
        if (outputFailed) throw std::runtime_error("cannot write events");
        if (options.repl) {
            repl.finish();
            if (consumeCancel()) {
                writeLine("Cancelled");
                continue;
            }
        }
        if (interrupted()) return interrupted();
        if (state.messages.empty()) throw std::runtime_error("missing model response");
        const auto* last = std::get_if<ai::AssistantMessage>(&state.messages.back());
        if (!last) throw std::runtime_error("expected final assistant response");
        if (last->stopReason == ai::StopReason::Error || last->stopReason == ai::StopReason::Aborted) {
            const auto error = last->errorMessage.value_or("request failed");
            if (!options.repl) throw std::runtime_error(error);
            writeLine("Error: " + terminalText(error));
            continue;
        }
        if (!options.repl && !options.json && i == options.prompts.size()) answer(*last);
    }
    return 0;
}
} // namespace picpp
