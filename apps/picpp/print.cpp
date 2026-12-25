#include "cli.hpp"
#include "repl.hpp"

#include <pi/coding-agent/session.hpp>
#include <pi/coding-agent/system_prompt.hpp>
#include <pi/coding-agent/tools.hpp>

#include <chrono>
#include <future>
#include <memory>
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

fs::path sessionDirectory(const Options& options, bool create) {
    const auto dir = options.sessionDir.empty() ? options.config / "sessions" : options.sessionDir;
    if (create && fs::create_directory(dir)) {
#ifndef _WIN32
        fs::permissions(dir, fs::perms::owner_all);
#endif
    }
    if (!fs::is_directory(fs::symlink_status(dir)))
        throw std::runtime_error("expected a session directory");
    return dir;
}

std::optional<SessionStore> startSession(const Options& options, const fs::path& root) {
    if (!options.session.empty()) {
        if (fs::exists(options.session)) return SessionStore::open(options.session, root);
        return SessionStore::create(options.session, root, sessionId());
    }
    if (!options.resume.empty() || options.continueRecent) {
        const auto dir = sessionDirectory(options, options.continueRecent);
        std::optional<std::string> id;
        if (!options.resume.empty()) id = options.resume;
        auto store = SessionStore::find(dir, root, id);
        if (store) return store;
        if (id) throw std::runtime_error("session id not found in this workspace");
        const auto fresh = sessionId();
        return SessionStore::create(dir / (fresh + ".jsonl"), root, fresh);
    }
    if (options.repl && !options.noSession) return SessionStore::inMemory(root, sessionId());
    return std::nullopt;
}

void saveSession(SessionStore& store, const Options& options, const std::string& target) {
    if (target.empty() && !store.file().empty()) {
        writeLine("Already saving session " + store.document().header.wire.at("id").get<std::string>());
        return;
    }
    const auto id = store.file().empty() ? store.document().header.wire.at("id").get<std::string>()
                                         : sessionId();
    const auto file = target.empty() ? sessionDirectory(options, true) / (id + ".jsonl")
                                     : fs::u8path(target);
    store = store.saveAs(file, id);
    writeLine("Saved session " + id + " to " + terminalText(store.file().u8string()));
}

agent::AgentLoopConfig configure(const Options& options, const fs::path& root,
                                 const std::optional<ModelSelection>& selection) {
    auto cfg = loadModelConfig(options.config, selection);
    addTools(options, root, cfg);
    SystemPromptOptions prompt;
    prompt.loadProjectInstructions = options.projectInstructions;
    cfg.systemPrompt = buildSystemPrompt(root, cfg, prompt);
    cfg.convertToLlm = sessionToLlm;
    return cfg;
}
} // namespace

int runSession(const Options& options) {
    for (const auto& input : options.prompts) {
        if (!validInput(input)) throw std::runtime_error("prompt must be UTF-8");
    }
    const auto root = fs::current_path();
    std::optional<ModelSelection> selection;
    if (!options.model.empty()) selection = ModelSelection{options.provider, options.model};
    auto cfg = configure(options, root, selection);
    auto store = startSession(options, root);
    agent::AgentOptions initial;
    if (store) {
        initial.initialMessages = store->document().context().messages;
        store->appendModelChange(cfg.model);
    }
    auto saved = initial.initialMessages.size();
    auto model = cfg.model;
    Repl repl(options.repl && terminalColor());
    bool outputFailed = false;
    auto makeAgent = [&](agent::AgentLoopConfig config, agent::AgentOptions history) {
        auto agent = std::make_unique<pi::agent::Agent>(std::move(config), std::move(history));
        if (options.json || options.repl) {
            agent->subscribe([&, self = agent.get()](const pi::agent::AgentEvent& event) {
                if (outputFailed) return;
                try {
                    if (options.repl)
                        repl.render(event);
                    else
                        emitLine(sessionEvent(event));
                } catch (const std::exception&) {
                    outputFailed = true;
                    self->abort();
                }
            });
        }
        return agent;
    };
    auto runtime = makeAgent(std::move(cfg), std::move(initial));
    if (options.json) {
        if (store)
            emitLine(store->document().header.wire);
        else
            emitLine(makeSessionHeader(root, sessionId()).wire);
    }

    auto command = [&](const ReplInput& line) {
        using Kind = ReplInput::Kind;
        if (line.kind == Kind::Save) {
            if (!store) throw std::runtime_error("saving disabled by --no-session");
            saveSession(*store, options, line.text);
        } else if (line.kind == Kind::New) {
            if (store) {
                auto fresh = SessionStore::inMemory(root, sessionId());
                fresh.appendModelChange(model);
                store = std::move(fresh);
            }
            runtime->reset();
            saved = 0;
            writeLine("New session started in memory.");
        } else if (line.kind == Kind::Model) {
            if (!line.text.empty()) {
                // The provider stream and credential callback are bound to the chosen model.
                auto next = configure(options, root, ModelSelection{"", line.text});
                (void)next.getApiKey(next.model.provider);
                auto chosen = next.model;
                agent::AgentOptions history;
                history.initialMessages = runtime->state().messages;
                auto replacement = makeAgent(std::move(next), std::move(history));
                if (store) store->appendModelChange(chosen);
                runtime = std::move(replacement);
                model = std::move(chosen);
            }
            writeLine("Model: " + terminalText(model.provider + "/" + model.id));
        }
    };

    std::size_t i = 0;
    while (i < options.prompts.size() || options.repl) {
        if (interrupted()) return interrupted();
        std::string input;
        if (i < options.prompts.size()) {
            input = options.prompts[i++];
        } else {
            auto line = repl.next();
            if (!line) return interrupted();
            if (!validInput(line->text)) {
                writeLine("Expected UTF-8 text.");
                continue;
            }
            if (line->kind != ReplInput::Kind::Prompt) {
                try {
                    command(*line);
                } catch (const std::exception& e) {
                    writeLine("Error: " + terminalText(e.what()));
                }
                continue;
            }
            input = std::move(line->text);
        }
        auto done = runtime->prompt(std::move(input));
        while (done.wait_for(std::chrono::milliseconds(25)) != std::future_status::ready) {
            if (interrupted()) {
                runtime->abort();
                break;
            }
        }
        done.get();
        const auto state = runtime->state();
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
