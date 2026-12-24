#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace picpp {
struct Options {
    bool json = false;
    bool projectInstructions = false;
    bool approvalInput = false;
    std::filesystem::path config, session, bash;
    std::string provider, model;
    std::vector<std::string> tools{"read"};
    std::vector<std::string> prompts;
};

void setupTerminal();
void writeLine(const std::string& text);
int interrupted();
bool terminalInput();
std::string readPrompt();
bool approve(const std::string& preview);
std::filesystem::path defaultConfig();
int runPrint(const Options& options);
} // namespace picpp
