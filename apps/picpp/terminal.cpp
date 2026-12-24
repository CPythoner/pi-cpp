#include "cli.hpp"

#include <atomic>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#ifdef _WIN32
#include <cstdio>
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <poll.h>
#include <unistd.h>
#endif

namespace picpp {
namespace {
std::atomic<int> status{0};
static_assert(std::atomic<int>::is_always_lock_free);

#ifdef _WIN32
BOOL WINAPI onControl(DWORD code) {
    if (code != CTRL_C_EVENT && code != CTRL_BREAK_EVENT) return FALSE;
    status.store(130);
    return TRUE;
}

std::filesystem::path environment(const wchar_t* name) {
    const auto n = GetEnvironmentVariableW(name, nullptr, 0);
    if (!n) return {};
    std::wstring text(n, L'\0');
    const auto used = GetEnvironmentVariableW(name, text.data(), n);
    if (!used || used >= n) throw std::runtime_error("cannot read configuration directory");
    text.resize(used);
    return text;
}
#else
void onSignal(int code) { status.store(128 + code); }
#endif

// Do not buffer ahead across approvals. A stalled pipe must not prevent cancellation.
std::size_t readInput(char* data, std::size_t count) {
    while (!interrupted()) {
#ifdef _WIN32
        auto handle = GetStdHandle(STD_INPUT_HANDLE);
        if (!handle || handle == INVALID_HANDLE_VALUE) return 0;
        if (GetFileType(handle) == FILE_TYPE_PIPE) {
            DWORD available = 0;
            if (!PeekNamedPipe(handle, nullptr, 0, nullptr, &available, nullptr)) {
                if (GetLastError() == ERROR_BROKEN_PIPE) return 0;
                break;
            }
            if (!available) {
                Sleep(25);
                continue;
            }
        }
        DWORD n = 0;
        if (ReadFile(handle, data, static_cast<DWORD>(count), &n, nullptr)) return n;
        if (GetLastError() == ERROR_BROKEN_PIPE) return 0;
        break;
#else
        pollfd fd{STDIN_FILENO, POLLIN, 0};
        const auto ready = poll(&fd, 1, 50);
        if (ready == 0 || (ready < 0 && errno == EINTR)) continue;
        if (ready < 0) break;
        const auto n = read(STDIN_FILENO, data, count);
        if (n >= 0) return static_cast<std::size_t>(n);
        if (errno != EINTR) break;
#endif
    }
    if (interrupted()) return 0;
    throw std::runtime_error("cannot read standard input");
}
} // namespace

void setupTerminal() {
#ifdef _WIN32
    _setmode(_fileno(stdout), _O_BINARY);
    // A console app launched from a new process group can inherit ignored Ctrl+C.
    // Restore delivery for an attached terminal without touching redirected jobs.
    if (terminalInput() && terminalOutput() && !SetConsoleCtrlHandler(nullptr, FALSE))
        throw std::runtime_error("cannot enable console interrupts");
    if (!SetConsoleCtrlHandler(onControl, TRUE))
        throw std::runtime_error("cannot handle console signals");
#else
    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);
    std::signal(SIGHUP, onSignal);
    std::signal(SIGPIPE, SIG_IGN);
#endif
}

void writeText(const std::string& text) {
#ifdef _WIN32
    // Keep redirected streams UTF-8 without changing the user's console code page.
    const auto handle = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD mode = 0;
    if (GetConsoleMode(handle, &mode)) {
        std::wstring wide(text.size(), L'\0');
        if (!text.empty()) {
            int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                                           static_cast<int>(text.size()), wide.data(),
                                           static_cast<int>(wide.size()));
            if (!size) throw std::runtime_error("invalid UTF-8 response");
            wide.resize(static_cast<std::size_t>(size));
        }
        std::size_t offset = 0;
        while (offset < wide.size()) {
            DWORD n = 0;
            if (!WriteConsoleW(handle, wide.data() + offset, static_cast<DWORD>(wide.size() - offset),
                               &n, nullptr) ||
                !n)
                throw std::runtime_error("cannot write console");
            offset += n;
        }
        return;
    }
#endif
    std::cout << text << std::flush;
    if (!std::cout) throw std::runtime_error("cannot write standard output");
}

void writeLine(const std::string& text) {
#ifdef _WIN32
    if (terminalOutput()) {
        writeText(text + "\r\n");
        return;
    }
#endif
    writeText(text + "\n");
}

bool consumeCancel() {
    int expected = 130;
    return status.compare_exchange_strong(expected, 0);
}

bool terminalOutput() {
#ifdef _WIN32
    DWORD mode;
    return GetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), &mode) != 0;
#else
    return isatty(STDOUT_FILENO) != 0;
#endif
}

bool terminalColor() {
#ifdef _WIN32
    if (!environment(L"NO_COLOR").empty() || environment(L"TERM") == L"dumb") return false;
    DWORD mode;
    return GetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), &mode) &&
           (mode & ENABLE_VIRTUAL_TERMINAL_PROCESSING);
#else
    if (std::getenv("NO_COLOR")) return false;
    const auto* term = std::getenv("TERM");
    if (term && std::string(term) == "dumb") return false;
    return term && *term;
#endif
}

std::optional<std::string> readTerminalLine() {
#ifdef _WIN32
    std::wstring wide;
    while (!interrupted()) {
        wchar_t chunk[1024];
        DWORD n = 0;
        if (!ReadConsoleW(GetStdHandle(STD_INPUT_HANDLE), chunk, 1024, &n, nullptr)) {
            if (interrupted()) return {};
            throw std::runtime_error("cannot read console");
        }
        if (!n || chunk[0] == 26) return {};
        wide.append(chunk, n);
        if (wide.size() > 1024 * 1024) throw std::runtime_error("input too long");
        if (wide.back() == L'\n') break;
    }
    if (interrupted()) return {};
    const auto n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(),
                                       static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (!n || n > 1024 * 1024) throw std::runtime_error("invalid console input");
    std::string line(n, '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), static_cast<int>(wide.size()),
                        line.data(), n, nullptr, nullptr);
    line.pop_back();
#else
    std::string line;
    char c;
    while (true) {
        if (!readInput(&c, 1)) return {};
        if (c == '\n') break;
        if (line.size() >= 1024 * 1024) throw std::runtime_error("input too long");
        line += c;
    }
#endif
    if (!line.empty() && line.back() == '\r') line.pop_back();
    return line;
}

int interrupted() { return status.load(); }

bool terminalInput() {
#ifdef _WIN32
    DWORD mode;
    return GetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), &mode) != 0;
#else
    return isatty(STDIN_FILENO) != 0;
#endif
}

std::filesystem::path defaultConfig() {
#ifdef _WIN32
    auto dir = environment(L"PICPP_CONFIG_DIR");
    if (!dir.empty()) return dir;
    auto home = environment(L"USERPROFILE");
    if (!home.empty()) return home / ".picpp";
#else
    if (const char* dir = std::getenv("PICPP_CONFIG_DIR"); dir && *dir) return dir;
    if (const char* home = std::getenv("HOME"); home && *home)
        return std::filesystem::path(home) / ".picpp";
#endif
    throw std::runtime_error("specify --config-dir");
}

std::string readPrompt() {
    std::string input;
    char buffer[4096];
    while (auto n = readInput(buffer, sizeof(buffer))) {
        if (input.size() + n > 1024 * 1024) throw std::runtime_error("stdin exceeds 1 MiB");
        input.append(buffer, n);
    }
    const auto first = input.find_first_not_of(" \t\r\n\v\f");
    if (first == std::string::npos) return {};
    return input.substr(first, input.find_last_not_of(" \t\r\n\v\f") - first + 1);
}

bool approve(const std::string& preview) {
    std::cerr << terminalText(preview) << "\nApprove once [yes/no]? " << std::flush;
    if (!std::cerr) return false;
    std::string answer;
    char ch;
    while (readInput(&ch, 1)) {
        if (ch == '\n') {
            if (!terminalInput()) std::cerr << '\n';
            return answer == "yes" || answer == "yes\r";
        }
        if (answer.size() < 5) answer.push_back(ch);
    }
    return false;
}
} // namespace picpp
