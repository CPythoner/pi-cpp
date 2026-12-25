#include "repl.hpp"
#include "cli.hpp"

namespace picpp {
using namespace pi;

// Model output and file previews are data. Drop C0, DEL and UTF-8 C1 controls.
std::string terminalText(const std::string& text) {
    std::string safe;
    for (std::size_t i = 0; i < text.size(); ++i) {
        auto c = static_cast<unsigned char>(text[i]);
        if (c == 0xc2 && i + 1 < text.size() && (text[i + 1] & 0xe0) == 0x80) {
            ++i;
        } else if ((c >= 32 && c != 127) || c == '\n' || c == '\t') {
            safe += text[i];
        }
    }
    return safe;
}

std::optional<ReplInput> Repl::next() const {
    using Kind = ReplInput::Kind;
    for (;;) {
        writeText(color_ ? "\033[36mpicpp\033[0m> " : "picpp> ");
        auto line = readTerminalLine();
        if (consumeCancel()) {
            writeLine("Cancelled");
            continue;
        }
        if (!line) return {};
        const auto first = line->find_first_not_of(" \t");
        if (first == std::string::npos) continue;
        if ((*line)[first] != '/') return ReplInput{Kind::Prompt, std::move(*line)};
        const auto end = line->find_first_of(" \t", first);
        const auto cmd = line->substr(first, end - first);
        const auto start = line->find_first_not_of(" \t", end);
        std::string arg;
        if (start != std::string::npos)
            arg = line->substr(start, line->find_last_not_of(" \t") - start + 1);
        if (cmd == "/compact") return ReplInput{Kind::Compact, std::move(arg)};
        if (cmd == "/model") return ReplInput{Kind::Model, std::move(arg)};
        if (cmd == "/save") return ReplInput{Kind::Save, std::move(arg)};
        if (cmd == "/fork" && !arg.empty()) return ReplInput{Kind::Fork, std::move(arg)};
        if (cmd == "/tree" && !arg.empty() && arg != "--summarize") {
            const auto split = arg.find_first_of(" \t");
            if (split == std::string::npos) return ReplInput{Kind::Navigate, std::move(arg)};
            if (arg.substr(arg.find_first_not_of(" \t", split)) == "--summarize")
                return ReplInput{Kind::Summarize, arg.substr(0, split)};
        }
        if (arg.empty()) {
            if (cmd == "/session") return ReplInput{Kind::Session, {}};
            if (cmd == "/tree") return ReplInput{Kind::Tree, {}};
            if (cmd == "/exit") return {};
            if (cmd == "/clear" || cmd == "/new") return ReplInput{Kind::New, {}};
            if (cmd == "/help") {
                writeLine("/model [ID]   Show or switch model (keeps history)\n"
                          "/session      Show active messages, tokens, recorded cost and context usage\n"
                          "/new, /clear  Start fresh in memory; unsaved history is discarded\n"
                          "/save [FILE]  Save and keep appending; never overwrite a file\n"
                          "/tree         List entry IDs and labels (* marks the current leaf)\n"
                          "/tree ID      Switch in this session (before user/custom, otherwise at ID)\n"
                          "/tree ID --summarize  Send the abandoned branch to this model and save a summary\n"
                          "/compact [FOCUS]  Summarize older context with this model; keep recent messages\n"
                          "/fork ID      Start a new file before a saved user message\n"
                          "/exit         Quit\nCtrl+C        Cancel current turn");
                continue;
            }
        }
        writeLine("Unknown command or invalid arguments. Try /help.");
    }
}

void Repl::finish() {
    if (text_) writeLine("");
    text_ = false;
}

void Repl::render(const agent::AgentEvent& event) {
    if (const auto* update = std::get_if<agent::EvMessageUpdate>(&event)) {
        if (const auto* delta = std::get_if<ai::EvTextDelta>(&update->assistantMessageEvent)) {
            auto text = terminalText(delta->delta);
            if (text.empty()) return;
            writeText(text);
            text_ = text.back() != '\n';
        }
    } else if (const auto* start = std::get_if<agent::EvToolExecutionStart>(&event)) {
        finish();
        writeLine(std::string(color_ ? "\033[36m" : "") + "[tool " + terminalText(start->toolName) +
                  "]" + (color_ ? "\033[0m" : ""));
    } else if (const auto* end = std::get_if<agent::EvToolExecutionEnd>(&event)) {
        const auto style = color_ ? (end->isError ? "\033[31m" : "\033[32m") : "";
        writeLine(std::string(style) + "[tool " + terminalText(end->toolName) +
                  (end->isError ? " failed]" : " done]") + (color_ ? "\033[0m" : ""));
    }
}
} // namespace picpp
