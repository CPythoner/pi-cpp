#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace picpp {
struct Options {
    bool repl = false;
    bool json = false;
    bool projectInstructions = false;
    bool approvalInput = false;
    bool continueRecent = false;
    bool restoreModel = false;
    bool noSession = false;
    bool autoCompact = true;
    std::string resume;
    std::filesystem::path config, session, sessionDir, bash;
    std::string provider, model;
    std::vector<std::string> tools{"read"};
    std::vector<std::string> prompts;
};

void setupTerminal();
bool terminalOutput();
bool terminalColor();
bool consumeCancel();
std::optional<std::string> readTerminalLine();
std::string terminalText(const std::string& text);
void writeText(const std::string& text);
void writeLine(const std::string& text);
int interrupted();
bool terminalInput();
std::string readPrompt();
bool approve(const std::string& preview);
std::filesystem::path defaultConfig();
int runSession(const Options& options);
} // namespace picpp
