#include "bash_process.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <algorithm>
#include <array>
#include <memory>
#include <vector>

namespace pi::coding_agent::detail {
namespace {
using Error = agent::AgentToolError;
namespace fs = std::filesystem;
struct Close {
    void operator()(HANDLE h) const noexcept {
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
};
using Handle = std::unique_ptr<void, Close>;
void require(bool ok, const char* message) {
    if (!ok) throw Error(std::string(message) + " (Windows " + std::to_string(GetLastError()) + ")");
}

std::wstring variable(const wchar_t* key) {
    auto n = GetEnvironmentVariableW(key, nullptr, 0);
    if (!n) return {};
    std::wstring value(n, L'\0');
    auto used = GetEnvironmentVariableW(key, value.data(), n);
    if (!used || used >= n) return {};
    value.resize(used);
    return value;
}

fs::path resolveBash(const fs::path& shell) {
    if (!shell.empty()) return fs::canonical(shell);
    for (auto key : {L"ProgramW6432", L"ProgramFiles", L"ProgramFiles(x86)"}) {
        auto base = fs::path(variable(key));
        if (!base.is_absolute()) continue;
        auto candidate = base / L"Git" / L"usr" / L"bin" / L"bash.exe";
        if (fs::is_regular_file(candidate)) return fs::canonical(candidate);
    }
    throw std::invalid_argument("Specify an absolute Git Bash executable in BashOptions::shellPath");
}

std::wstring environment(const fs::path& shell) {
    const auto system = fs::path(variable(L"SystemRoot"));
    if (!system.is_absolute()) throw Error("SystemRoot unavailable");
    const auto bin = shell.parent_path();
    std::wstring block;
    auto add = [&](const std::wstring& s) {
        block += s;
        block += L'\0';
    };
    add(L"LANG=C.UTF-8");
    add(L"PATH=" + bin.native() + L";" + (bin.parent_path() / L"usr" / L"bin").native() + L";" +
        (system / L"System32").native() + L";" + system.native());
    add(L"SystemRoot=" + system.native());
    block += L'\0';
    return block;
}

// Quote exactly one Windows argument. Backslashes before a quote or the
// closing delimiter must be doubled. No cmd.exe layer is involved.
std::wstring quote(const std::wstring& s) {
    std::wstring value = L"\"";
    std::size_t slashes = 0;
    for (auto c : s) {
        if (c == L'\\') {
            ++slashes;
            continue;
        }
        value.append(c == L'"' ? 2 * slashes + 1 : slashes, L'\\');
        slashes = 0;
        value += c;
    }
    value.append(2 * slashes, L'\\');
    return value + L'"';
}

struct Attributes {
    std::vector<unsigned char> bytes;
    LPPROC_THREAD_ATTRIBUTE_LIST list = nullptr;
    Attributes() {
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        bytes.resize(size);
        list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(bytes.data());
        require(InitializeProcThreadAttributeList(list, 1, 0, &size) != 0,
                "Cannot initialize handle list");
    }
    ~Attributes() { DeleteProcThreadAttributeList(list); }
};

struct Child {
    Handle process;
    Handle thread;
    Handle job;
    bool assigned = false;
    ~Child() {
        if (!process) return;
        if (assigned)
            TerminateJobObject(job.get(), 1);
        else
            TerminateProcess(process.get(), 1);
        WaitForSingleObject(process.get(), 5000);
    }
};
} // namespace

struct BashProcess::Location {
    Handle directory;
    explicit Location(const fs::path& root)
        : directory(CreateFileW(root.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                nullptr, OPEN_EXISTING,
                                FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr)) {
        require(directory.get() != INVALID_HANDLE_VALUE, "Cannot open Bash workspace");
        BY_HANDLE_FILE_INFORMATION info{};
        require(GetFileInformationByHandle(directory.get(), &info) != 0, "Cannot inspect Bash workspace");
        if (!(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
            (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
            throw Error("Invalid Bash workspace");
    }
};
BashProcess::BashProcess(const fs::path& root, const fs::path& shell)
    : workspace(fs::canonical(root)), executable(resolveBash(shell)),
      location_(std::make_shared<Location>(workspace)) {
    if (!fs::is_regular_file(executable)) throw std::invalid_argument("Git Bash executable unavailable");
}

int BashProcess::run(const std::string& command,
                     const std::function<void(std::string_view)>& observe) const {
    Location current(workspace);
    BY_HANDLE_FILE_INFORMATION a{}, b{};
    if (!GetFileInformationByHandle(location_->directory.get(), &a) ||
        !GetFileInformationByHandle(current.directory.get(), &b) ||
        a.dwVolumeSerialNumber != b.dwVolumeSerialNumber || a.nFileIndexHigh != b.nFileIndexHigh ||
        a.nFileIndexLow != b.nFileIndexLow)
        throw Error("Bash workspace changed");
    SECURITY_ATTRIBUTES sa{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE reader = nullptr, writer = nullptr;
    require(CreatePipe(&reader, &writer, &sa, 0) != 0, "Cannot create Bash pipe");
    Handle input(reader), output(writer);
    require(SetHandleInformation(reader, HANDLE_FLAG_INHERIT, 0) != 0, "Cannot protect Bash reader");
    Handle nullInput(CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                                 OPEN_EXISTING, 0, nullptr));
    require(nullInput.get() != INVALID_HANDLE_VALUE, "Cannot open NUL");
    HANDLE inherited[] = {nullInput.get(), writer};
    Attributes attributes;
    require(UpdateProcThreadAttribute(attributes.list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited,
                                      sizeof(inherited), nullptr, nullptr) != 0,
            "Cannot restrict inherited handles");
    STARTUPINFOEXW start{};
    start.StartupInfo.cb = sizeof(start);
    start.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    start.StartupInfo.hStdInput = nullInput.get();
    start.StartupInfo.hStdOutput = writer;
    start.StartupInfo.hStdError = writer;
    start.lpAttributeList = attributes.list;
    Child child;
    child.job.reset(CreateJobObjectW(nullptr, nullptr));
    require(child.job != nullptr, "Cannot create Bash Job Object");
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    require(SetInformationJobObject(child.job.get(), JobObjectExtendedLimitInformation, &limits,
                                    sizeof(limits)) != 0,
            "Cannot configure Bash Job Object");
    auto env = environment(executable);
    auto args =
        quote(executable.native()) + L" --noprofile --norc -c " + quote(fs::u8path(command).native());
    PROCESS_INFORMATION pi{};
    observe({});
    require(CreateProcessW(executable.c_str(), args.data(), nullptr, nullptr, TRUE,
                           CREATE_SUSPENDED | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT |
                               EXTENDED_STARTUPINFO_PRESENT,
                           env.data(), workspace.c_str(), &start.StartupInfo, &pi) != 0,
            "Cannot start Git Bash");
    child.process.reset(pi.hProcess);
    child.thread.reset(pi.hThread);
    output.reset();
    require(AssignProcessToJobObject(child.job.get(), child.process.get()) != 0,
            "Cannot attach Bash Job Object");
    child.assigned = true;
    observe({});
    require(ResumeThread(child.thread.get()) != static_cast<DWORD>(-1), "Cannot resume Git Bash");
    std::array<char, 8192> buffer;
    bool finished = false;
    DWORD status = 0;
    for (;;) {
        observe({});
        if (!finished) {
            const auto state = WaitForSingleObject(child.process.get(), 0);
            require(state != WAIT_FAILED, "Cannot wait for Git Bash");
            if (state == WAIT_OBJECT_0) {
                require(GetExitCodeProcess(child.process.get(), &status) != 0,
                        "Cannot get Git Bash exit code");
                require(TerminateJobObject(child.job.get(), 1) != 0, "Cannot stop background processes");
                finished = true;
            }
        }
        DWORD available = 0;
        if (!PeekNamedPipe(reader, nullptr, 0, nullptr, &available, nullptr))
            require(GetLastError() == ERROR_BROKEN_PIPE, "Cannot poll Git Bash output");
        if (available) {
            DWORD count = 0;
            require(ReadFile(reader, buffer.data(),
                             std::min(available, static_cast<DWORD>(buffer.size())), &count,
                             nullptr) != 0,
                    "Cannot read Git Bash output");
            observe({buffer.data(), count});
        } else if (finished)
            return static_cast<int>(status);
        else
            require(WaitForSingleObject(child.process.get(), 10) != WAIT_FAILED,
                    "Cannot wait for Git Bash");
    }
}
} // namespace pi::coding_agent::detail
