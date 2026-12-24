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

std::optional<std::string> Repl::next(const std::string& model) const {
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
        if ((*line)[first] != '/') return line;
        const auto cmd = line->substr(first, line->find_last_not_of(" \t") - first + 1);
        if (cmd == "/exit") return {};
        if (cmd == "/help")
            writeLine("/model  Show current model\n/exit   Quit\nCtrl+C  Cancel current turn");
        else if (cmd == "/model")
            writeLine(terminalText(model));
        else
            writeLine("Unknown command. Try /help.");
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
