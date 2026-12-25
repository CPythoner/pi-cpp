#include "cli.hpp"
#include "repl.hpp"

#include <pi/coding-agent/session.hpp>
#include <pi/coding-agent/system_prompt.hpp>
#include <pi/coding-agent/tools.hpp>

#include <algorithm>
#include <chrono>
#include <future>
#include <iomanip>
#include <locale>
#include <memory>
#include <random>
#include <sstream>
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
        if (options.restoreModel || fs::exists(options.session)) return SessionStore::open(options.session, root);
        return SessionStore::create(options.session, root, sessionId());
    }
    if (!options.resume.empty() || options.continueRecent) {
        const auto dir = sessionDirectory(options, options.continueRecent && !options.restoreModel);
        std::optional<std::string> id;
        if (!options.resume.empty()) id = options.resume;
        auto store = SessionStore::find(dir, root, id);
        if (store) return store;
        if (id) throw std::runtime_error("session id not found in this workspace");
        if (options.restoreModel) throw std::runtime_error("no session to restore in this workspace");
        const auto fresh = sessionId();
        return SessionStore::create(dir / (fresh + ".jsonl"), root, fresh);
    }
    if (options.repl && !options.noSession) return SessionStore::inMemory(root, sessionId());
    return std::nullopt;
}

// Keep each entry on a single line, including labels and prompts from other clients.
std::string preview(const std::string& value) {
    auto text = terminalText(value);
    std::replace(text.begin(), text.end(), '\n', ' ');
    std::replace(text.begin(), text.end(), '\t', ' ');
    if (text.size() > 96) {
        std::size_t end = 96;
        while (end && (static_cast<unsigned char>(text[end]) & 0xc0) == 0x80) --end;
        text.resize(end);
        text += "...";
    }
    return text;
}

// Do all model work off the terminal thread. Only the caller may commit the result.
template <typename Work>
bool runSummary(Work work) {
    auto cancel = std::make_shared<ai::CancellationToken>();
    auto task = std::async(std::launch::async, std::move(work), cancel);
    while (task.wait_for(std::chrono::milliseconds(25)) != std::future_status::ready) {
        if (interrupted()) {
            cancel->request();
            break;
        }
    }
    task.wait();
    if (consumeCancel()) {
        writeLine("Cancelled");
        return false;
    }
    if (interrupted()) return false;
    task.get();
    return true;
}

void showSession(const SessionStats& stats, const ai::Model& model) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << "Session: " << (stats.sessionId.empty() ? "disabled" : terminalText(stats.sessionId))
        << "\nFile: " << (stats.sessionFile.empty() ? "in memory" : terminalText(stats.sessionFile.u8string()))
        << "\nModel: " << terminalText(model.provider + "/" + model.id)
        << "\nMessages: " << stats.totalMessages << " (user " << stats.userMessages
        << ", assistant " << stats.assistantMessages << ", tool results " << stats.toolResults << ")"
        << "\nTool calls: " << stats.toolCalls
        << "\nTokens: " << stats.tokens.total << " (input " << stats.tokens.input
        << ", output " << stats.tokens.output << ", cache read " << stats.tokens.cacheRead
        << ", cache write " << stats.tokens.cacheWrite << ")"
        << "\nRecorded cost: ";
    if (stats.cost > 0)
        out << "$" << std::setprecision(9) << stats.cost;
    else
        out << "zero or unavailable";
    out << "\nContext: ";
    if (const auto& ctx = stats.contextUsage) {
        if (ctx->tokens) {
            out << *ctx->tokens << " / " << ctx->contextWindow << " ("
                << std::fixed << std::setprecision(2) << *ctx->percent << "%)";
            if (ctx->estimated) out << " estimated";
        } else {
            out << "unknown / " << ctx->contextWindow << " (awaiting usage after compaction)";
        }
    } else {
        out << "unknown window";
    }
    writeLine(out.str());
}

void showTree(const SessionDocument& doc) {
    if (doc.entries.empty()) writeLine("Empty session.");
    if (!doc.leaf && !doc.entries.empty()) writeLine("* Before root");
    for (const auto& node : doc.tree()) {
        const auto& entry = doc.entries[node.index];
        const auto& row = entry.wire;
        std::string line = node.index == doc.leaf ? "* " : "  ";
        line += std::string(std::min<std::size_t>(node.depth, 12) * 2, ' ');
        if (node.depth > 12) line += "[" + std::to_string(node.depth) + "] ";
        const auto& id = row.at("id").get_ref<const std::string&>();
        line += (id.find_first_of(" \t\n") == std::string::npos && terminalText(id) == id
                     ? id : "[invalid ID]") + " ";
        if (entry.kind == SessionEntryKind::Message) {
            const auto& msg = row.at("message");
            line += preview(msg.at("role").get_ref<const std::string&>());
            if (msg.at("role") == "user") {
                const auto& content = msg.at("content");
                if (content.is_string())
                    line += " " + preview(content.get_ref<const std::string&>());
                else
                    for (const auto& block : content) {
                        if (block.at("type") != "text") continue;
                        line += " " + preview(block.at("text").get_ref<const std::string&>());
                        break;
                    }
            }
        } else {
            line += row.at("type").get<std::string>();
        }
        if (node.labelIndex) {
            const auto& label = doc.entries[*node.labelIndex].wire.at("label");
            line += " [" + preview(label.get_ref<const std::string&>()) + "]";
        }
        writeLine(line);
    }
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
    std::optional<SessionStore> store;
    SessionContext context;
    if (options.restoreModel) {
        store = startSession(options, root);
        if (!store) throw std::runtime_error("no session to restore");
        context = store->document().context();
        selection = context.model;
        if (!selection || selection->provider.empty() || selection->model.empty())
            throw std::runtime_error("session has no saved model");
    }
    auto cfg = configure(options, root, selection);
    if (options.restoreModel) {
        (void)cfg.getApiKey(cfg.model.provider);
    } else {
        store = startSession(options, root);
        if (store) context = store->document().context();
    }
    agent::AgentOptions initial;
    initial.initialMessages = std::move(context.messages);
    if (store && (!context.model || context.model->provider != cfg.model.provider ||
                  context.model->model != cfg.model.id))
        store->appendModelChange(cfg.model);
    auto saved = initial.initialMessages.size();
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
    auto runtime = makeAgent(cfg, std::move(initial));
    if (options.json) {
        if (store)
            emitLine(store->document().header.wire);
        else
            emitLine(makeSessionHeader(root, sessionId()).wire);
    }

    using Action = AutoCompactionAction;
    using Phase = AutoCompactionPhase;
    bool checkRestored = true;
    auto compact = [&](const std::string& focus, std::optional<Action> action) {
        CompactionOptions settings;
        settings.customInstructions = focus;
        CompactionEntry result;
        if (!runSummary([&](auto token) {
                result = generateCompaction(store->document(), cfg, settings, token);
            })) return false;
        store->appendCompaction(result);
        agent::AgentOptions history;
        history.initialMessages = store->document().context().messages;
        // The empty failed reply stays in JSONL. continueRun resumes the preceding user/tool result.
        if (action == Action::Retry) history.initialMessages.pop_back();
        const auto count = history.initialMessages.size();
        runtime = makeAgent(cfg, std::move(history));
        saved = count;
        writeLine(std::string(action ? "Auto-compacted " : "Compacted ") + std::to_string(result.tokensBefore) +
                  " estimated tokens. Retained " + std::to_string(count - 1) +
                  " messages plus summary" + (store->file().empty() ? " in memory." : "."));
        return true;
    };

    auto automatic = [&](Phase phase) -> std::optional<Action> {
        if (!options.repl || !options.autoCompact || !store) return Action::None;
        try {
            const auto action = autoCompactionAction(store->document(), cfg.model, phase);
            if (action == Action::None) return action;
            writeLine(action == Action::Threshold ? "Context near limit. Summarizing..."
                                                  : "Context overflow. Summarizing...");
            if (!compact({}, action)) return std::nullopt;
            return action;
        } catch (const std::exception& e) {
            writeLine("Automatic compaction failed: " + terminalText(e.what()));
            return Action::None;
        }
    };

    auto command = [&](const ReplInput& line) {
        using Kind = ReplInput::Kind;
        if (line.kind == Kind::Session)
            return showSession(getSessionStats(runtime->state(), store ? &*store : nullptr), cfg.model);
        if (line.kind == Kind::Compact || line.kind == Kind::Navigate || line.kind == Kind::Summarize) {
            if (!store) throw std::runtime_error("session commands disabled by --no-session");
            if (line.kind == Kind::Compact) {
                compact(line.text, std::nullopt);
                return;
            }
            std::optional<BranchSummary> summary;
            if (line.kind == Kind::Summarize && !runSummary([&](auto token) {
                    summary = generateBranchSummary(store->document(), line.text, cfg, token);
                })) return;
            agent::AgentOptions history;
            history.initialMessages = store->navigate(line.text, summary).messages;
            const auto count = history.initialMessages.size();
            runtime = makeAgent(cfg, std::move(history));
            saved = count;
            checkRestored = true;
            if (summary)
                writeLine(store->file().empty() ? "Summary saved in memory. Selected branch."
                                                : "Summary saved. Selected branch.");
            else
                writeLine("Selected branch.");
        } else if (line.kind == Kind::Tree || line.kind == Kind::Fork) {
            if (!store) throw std::runtime_error("session commands disabled by --no-session");
            if (line.kind == Kind::Tree) return showTree(store->document());
            if (store->file().empty()) throw std::runtime_error("use /save before /fork");
            const auto id = sessionId();
            auto fork = store->forkBefore(line.text, id);
            agent::AgentOptions history;
            history.initialMessages = fork.document().context().messages;
            const auto count = history.initialMessages.size();
            auto replacement = makeAgent(cfg, std::move(history));
            fork.appendModelChange(cfg.model);
            const auto file = store->file().parent_path() / (id + ".jsonl");
            store = fork.saveAs(file, id);
            runtime = std::move(replacement);
            saved = count;
            checkRestored = true;
            writeLine("Forked session " + id + " to " + terminalText(file.u8string()));
        } else if (line.kind == Kind::Save) {
            if (!store) throw std::runtime_error("saving disabled by --no-session");
            saveSession(*store, options, line.text);
        } else if (line.kind == Kind::New) {
            if (store) {
                auto fresh = SessionStore::inMemory(root, sessionId());
                fresh.appendModelChange(cfg.model);
                store = std::move(fresh);
            }
            runtime->reset();
            saved = 0;
            writeLine("New session started in memory.");
        } else if (line.kind == Kind::Model) {
            if (!line.text.empty()) {
                auto next = loadModelConfig(options.config, ModelSelection{"", line.text});
                // Retain the same tool instances and prompt for subsequent summaries and forks.
                next.tools = cfg.tools;
                next.toolExecution = cfg.toolExecution;
                next.systemPrompt = cfg.systemPrompt;
                next.convertToLlm = cfg.convertToLlm;
                runtime->switchModel(next, [&](const ai::Model& model) {
                    if (store) store->appendModelChange(model);
                });
                cfg = std::move(next);
                checkRestored = true;
            }
            writeLine("Model: " + terminalText(cfg.model.provider + "/" + cfg.model.id));
        }
    };

    auto finishRun = [&](std::future<void> done) {
        while (done.wait_for(std::chrono::milliseconds(25)) != std::future_status::ready) {
            if (interrupted()) {
                runtime->abort();
                break;
            }
        }
        done.get();
        auto state = runtime->state();
        if (store) {
            for (; saved < state.messages.size(); ++saved)
                store->appendMessage(state.messages[saved]);
        }
        if (outputFailed) throw std::runtime_error("cannot write events");
        if (options.repl) repl.finish();
        return state;
    };
    auto cancelled = [&]() {
        if (!options.repl || !consumeCancel()) return false;
        writeLine("Cancelled");
        return true;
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
        if (checkRestored) {
            checkRestored = false;
            if (!automatic(Phase::BeforePrompt)) continue;
        }
        auto state = finishRun(runtime->prompt(std::move(input)));
        if (cancelled()) continue;
        if (interrupted()) return interrupted();
        const auto action = automatic(Phase::AfterTurn);
        if (!action) continue;
        if (*action == Action::Retry) {
            if (cancelled()) continue;
            if (interrupted()) return interrupted();
            writeLine("Retrying once with compacted context.");
            state = finishRun(runtime->continueRun());
            if (cancelled()) continue;
            if (interrupted()) return interrupted();
        }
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
