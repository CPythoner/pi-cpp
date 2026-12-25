#include "bash_process.hpp"

#include <array>
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/syscall.h>
#endif

namespace pi::coding_agent::detail {
namespace {
using Error = agent::AgentToolError;
namespace fs = std::filesystem;

struct Fd {
    int value;
    explicit Fd(int fd) : value(fd) {
        if (fd < 0) throw Error("Cannot open Bash descriptor");
        if (fd <= 2) {
            value = ::fcntl(fd, F_DUPFD_CLOEXEC, 3);
            ::close(fd);
            if (value < 0) throw Error("Cannot move Bash descriptor");
        }
    }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    void close() {
        if (value >= 0) ::close(value);
        value = -1;
    }
    ~Fd() { close(); }
};

struct Group {
    pid_t pid;
    int finish() {
        // Reap only after signalling the group. WNOWAIT keeps the leader's
        // pid reserved even when a background process still owns stdout.
        ::kill(-pid, SIGKILL);
        ::kill(pid, SIGKILL);
        int status = 0;
        pid_t result;
        do {
            result = ::waitpid(pid, &status, 0);
        } while (result < 0 && errno == EINTR);
        pid = -1;
        if (result < 0) return -1;
        return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
    }
    ~Group() {
        if (pid > 0) finish();
    }
};

void closeOtherDescriptors(long maximum) {
#if defined(__linux__) && defined(SYS_close_range)
    if (::syscall(SYS_close_range, 3u, ~0u, 0u) == 0) return;
#endif
    for (long i = 3; i < maximum; ++i)
        ::close(static_cast<int>(i));
}
} // namespace

struct BashProcess::Location {
    Fd directory;
    explicit Location(const fs::path& root)
        : directory(::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)) {}
};

BashProcess::BashProcess(const fs::path& root, const fs::path& shell)
    : workspace(fs::canonical(root)),
      executable(fs::canonical(shell.empty() ? fs::path("/bin/bash") : shell)),
      location_(std::make_shared<Location>(workspace)) {
    if (!fs::is_regular_file(executable) || ::access(executable.c_str(), X_OK) != 0)
        throw std::invalid_argument("Bash executable unavailable");
}

int BashProcess::run(const std::string& command,
                     const std::function<void(std::string_view)>& observe) const {
    const int dir = location_->directory.value;
    struct stat held {
    }, current{};
    if (::fstat(dir, &held) != 0 || ::lstat(workspace.c_str(), &current) != 0 ||
        held.st_dev != current.st_dev || held.st_ino != current.st_ino)
        throw Error("Bash workspace changed");
    int pipes[2];
#ifdef __linux__
    if (::pipe2(pipes, O_CLOEXEC) != 0) throw Error("Cannot create Bash pipe");
#else
    if (::pipe(pipes) != 0) throw Error("Cannot create Bash pipe");
#endif
    Fd input(pipes[0]), output(pipes[1]);
    if (::fcntl(input.value, F_SETFD, FD_CLOEXEC) < 0 || ::fcntl(output.value, F_SETFD, FD_CLOEXEC) < 0 ||
        ::fcntl(input.value, F_SETFL, O_NONBLOCK) < 0)
        throw Error("Cannot configure Bash pipe");
    Fd nullInput(::open("/dev/null", O_RDONLY | O_CLOEXEC));
    const char* argv[] = {executable.c_str(), "--noprofile", "--norc", "-c", command.c_str(), nullptr};
    const char* env[] = {"PATH=/usr/bin:/bin:/usr/sbin:/sbin:/opt/homebrew/bin:/usr/local/bin",
                         "LANG=en_US.UTF-8", nullptr};
    const auto maximum = ::sysconf(_SC_OPEN_MAX);
    if (maximum < 0) throw Error("Cannot determine descriptor limit");
    observe({});
    const auto child = ::fork();
    if (child < 0) throw Error("Cannot start Bash");
    if (child == 0) {
        // Only async-signal-safe calls until exec. No host environment or stdin.
        // The parent also sets the group. On macOS the racing call can fail
        // even after the parent has made us the group leader.
        if (::setpgid(0, 0) != 0 && ::getpgrp() != ::getpid()) ::_exit(126);
        if (::fchdir(dir) != 0 || ::dup2(nullInput.value, 0) < 0 ||
            ::dup2(output.value, 1) < 0 || ::dup2(output.value, 2) < 0)
            ::_exit(126);
        closeOtherDescriptors(maximum);
        ::execve(argv[0], const_cast<char* const*>(argv), const_cast<char* const*>(env));
        ::_exit(127);
    }
    Group group{child};
    ::setpgid(child, child);
    output.close();
    bool eof = false;
    int code = -1;
    std::array<char, 8192> buf;
    for (;;) {
        observe({});
        if (code < 0) {
            siginfo_t info{};
            if (::waitid(P_PID, static_cast<id_t>(child), &info, WEXITED | WNOHANG | WNOWAIT) < 0) {
                if (errno == EINTR) continue;
                if (errno == ECHILD) group.pid = -1;
                throw Error("Cannot wait for Bash");
            }
            if (info.si_pid == child) {
                code = group.finish();
                if (code < 0) throw Error("Cannot collect Bash status");
            }
        }
        if (!eof) {
            const auto n = ::read(input.value, buf.data(), buf.size());
            if (n > 0) {
                observe({buf.data(), static_cast<std::size_t>(n)});
                continue;
            }
            if (n == 0)
                eof = true;
            else if (errno == EINTR)
                continue;
            else if (errno != EAGAIN && errno != EWOULDBLOCK)
                throw Error("Cannot read Bash output");
        }
        if (code >= 0) return code;
        pollfd pfd{eof ? -1 : input.value, POLLIN, 0};
        if (::poll(&pfd, 1, 10) < 0 && errno != EINTR) throw Error("Cannot poll Bash output");
    }
}
} // namespace pi::coding_agent::detail
