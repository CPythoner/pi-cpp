#include "workspace.hpp"
#include "mutation_queue.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <random>
#include <utility>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace pi::coding_agent {
namespace {
namespace fs = std::filesystem;
using Error = agent::AgentToolError;
using Signal = ai::CancellationToken;
constexpr std::size_t maxSize = 1024 * 1024;
constexpr const char* conflict = "Workspace changed since preview. Read again before modifying.";

void checkCancelled(const Signal& signal) {
    if (signal.requested()) throw Error("Operation aborted");
}

void validateText(const std::string& text) {
    if (text.size() > maxSize) throw Error("File exceeds 1 MiB");
    if (text.find('\0') != std::string::npos) throw Error("Binary file");
    try {
        (void)nlohmann::json(text).dump();
    } catch (const nlohmann::json::type_error&) {
        throw Error("Expected UTF-8 text");
    }
}

std::string foldAscii(std::string text) {
    for (char& c : text)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return text;
}

fs::path relativePath(const std::string& input, bool mutation = false) {
    if (input.empty() || input.find('\0') != std::string::npos || input.find(':') != std::string::npos ||
        input.front() == '/' || input.front() == '\\')
        throw Error("Expected a workspace-relative file path");
    auto path = fs::u8path(input);
    if (path.has_root_path() || !path.has_filename() || path.filename() == ".")
        throw Error("Invalid workspace path");
    for (const auto& part : path) {
        if (part == "..") throw Error("Parent traversal is not allowed");
        auto name = foldAscii(part.u8string());
        if (mutation &&
            (name == ".git" || name == ".pi-cpp" || name.find_first_of("\r\n") != std::string::npos))
            throw Error("Protected or invalid workspace path");
#ifdef _WIN32
        if (part != "." && (part.native().back() == L' ' || part.native().back() == L'.'))
            throw Error("Ambiguous Windows path component");
        auto stem = name.substr(0, name.find('.'));
        if (stem == "con" || stem == "prn" || stem == "aux" || stem == "nul" ||
            (stem.size() == 4 && (stem.substr(0, 3) == "com" || stem.substr(0, 3) == "lpt")))
            throw Error("Reserved Windows path");
#endif
    }
    return path.lexically_normal();
}

#ifdef _WIN32
struct CloseHandleDeleter {
    void operator()(HANDLE h) const noexcept { CloseHandle(h); }
};
using File = std::unique_ptr<void, CloseHandleDeleter>;
using Info = BY_HANDLE_FILE_INFORMATION;
Info inspect(const File& file) {
    Info info{};
    if (GetFileType(file.get()) != FILE_TYPE_DISK || !GetFileInformationByHandle(file.get(), &info) ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
        throw Error("Expected a workspace path without links");
    return info;
}
File openChecked(const fs::path& path, bool directory, bool missing = false) {
    const auto h = CreateFileW(path.c_str(), directory ? FILE_READ_ATTRIBUTES : GENERIC_READ,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                               FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (missing && GetLastError() == ERROR_FILE_NOT_FOUND) return {};
        throw Error("Cannot open workspace path");
    }
    File file(h);
    auto info = inspect(file);
    if (((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) != directory ||
        (!directory && info.nNumberOfLinks != 1))
        throw Error("Expected a regular workspace path without links");
    return file;
}
bool same(const Info& a, const Info& b, bool directory) {
    return a.dwVolumeSerialNumber == b.dwVolumeSerialNumber && a.nFileIndexHigh == b.nFileIndexHigh &&
           a.nFileIndexLow == b.nFileIndexLow && a.dwFileAttributes == b.dwFileAttributes &&
           (directory || (CompareFileTime(&a.ftLastWriteTime, &b.ftLastWriteTime) == 0 &&
                          CompareFileTime(&a.ftCreationTime, &b.ftCreationTime) == 0));
}
#else
struct File {
    int fd;
    explicit File(int descriptor) : fd(descriptor) {
        if (fd < 0) throw Error("Cannot open workspace path");
    }
    ~File() {
        if (fd >= 0) ::close(fd);
    }
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    File(File&& other) noexcept : fd(std::exchange(other.fd, -1)) {}
};
using Info = struct stat;
Info inspect(const File& file) {
    Info info{};
    if (::fstat(file.fd, &info) != 0) throw Error("Cannot inspect workspace path");
    return info;
}
bool same(const Info& a, const Info& b, bool directory) {
    if (a.st_dev != b.st_dev || a.st_ino != b.st_ino || a.st_mode != b.st_mode || a.st_uid != b.st_uid ||
        a.st_gid != b.st_gid)
        return false;
    if (directory) return true;
#ifdef __APPLE__
    return a.st_ctimespec.tv_sec == b.st_ctimespec.tv_sec &&
           a.st_ctimespec.tv_nsec == b.st_ctimespec.tv_nsec;
#else
    return a.st_ctim.tv_sec == b.st_ctim.tv_sec && a.st_ctim.tv_nsec == b.st_ctim.tv_nsec;
#endif
}
#endif

struct Snapshot {
    std::optional<std::string> text;
    Info info{};
    bool matches(const Snapshot& other) const {
        return text == other.text && (!text || same(info, other.info, false));
    }
};

// Keep directory handles live until the last operation on that path.
struct Parent {
    std::vector<File> handles;
    std::vector<Info> chain;
    bool complete = true;
#ifdef _WIN32
    fs::path base;
#else
    int fd;
#endif

    Snapshot load(const fs::path& name, const Signal& signal) const {
        if (!complete) return {};
#ifdef _WIN32
        auto file = openChecked(base / name, false, true);
        if (!file) return {};
#else
        const int raw = ::openat(fd, name.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
        if (raw < 0 && errno == ENOENT) return {};
        File file(raw);
#endif
        const auto info = inspect(file);
#ifndef _WIN32
        if (!S_ISREG(info.st_mode) || info.st_nlink != 1)
            throw Error("Expected a regular workspace file without links");
#endif
        std::array<char, 16384> buffer;
        std::string text;
        for (;;) {
            checkCancelled(signal);
#ifdef _WIN32
            DWORD n = 0;
            if (!ReadFile(file.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &n, nullptr))
                throw Error("Cannot read workspace file");
#else
            const auto n = ::read(file.fd, buffer.data(), buffer.size());
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) throw Error("Cannot read workspace file");
#endif
            if (!n) break;
            if (text.size() + static_cast<std::size_t>(n) > maxSize) throw Error("File exceeds 1 MiB");
            text.append(buffer.data(), static_cast<std::size_t>(n));
        }
        if (!same(info, inspect(file), false)) throw Error(conflict);
        validateText(text);
        checkCancelled(signal);
        return {std::move(text), info};
    }
};

class StagedFile {
    const Parent& parent_;
    fs::path name_;
    bool live_ = false;
#ifndef _WIN32
    Info staged_{};
#endif
public:
    explicit StagedFile(const Parent& parent)
        : parent_(parent), name_(".picpp-" + std::to_string(std::random_device{}()) + "-" +
                                 std::to_string(std::random_device{}()) + ".tmp") {}
    StagedFile(const StagedFile&) = delete;
    StagedFile& operator=(const StagedFile&) = delete;
    ~StagedFile() {
        if (!live_) return;
#ifdef _WIN32
        DeleteFileW((parent_.base / name_).c_str());
#else
        ::unlinkat(parent_.fd, name_.c_str(), 0);
#endif
    }
    void write(const std::string& text, const Snapshot& old, const Signal& signal) {
#ifdef _WIN32
        (void)old;
        auto raw = CreateFileW((parent_.base / name_).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
        if (raw == INVALID_HANDLE_VALUE) throw Error("Cannot create staged file");
        File file(raw);
#else
        File file(::openat(parent_.fd, name_.c_str(),
                           O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
#endif
        live_ = true;
        for (std::size_t pos = 0; pos < text.size();) {
            checkCancelled(signal);
#ifdef _WIN32
            DWORD n = 0;
            if (!WriteFile(file.get(), text.data() + pos, static_cast<DWORD>(text.size() - pos), &n,
                           nullptr) ||
                !n)
                throw Error("Temporary write failed");
#else
            const auto n = ::write(file.fd, text.data() + pos, text.size() - pos);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) throw Error("Temporary write failed");
#endif
            pos += static_cast<std::size_t>(n);
        }
#ifdef _WIN32
        if (!FlushFileBuffers(file.get())) throw Error("Cannot flush change");
#else
        if (old.text && inspect(file).st_gid != old.info.st_gid &&
            ::fchown(file.fd, static_cast<uid_t>(-1), old.info.st_gid) != 0)
            throw Error("Cannot preserve file group");
        if (old.text && ::fchmod(file.fd, old.info.st_mode & 0777) != 0)
            throw Error("Cannot preserve file permissions");
        if (::fsync(file.fd) != 0) throw Error("Cannot flush change");
        staged_ = inspect(file);
#endif
    }
    void publish(const fs::path& name, bool existing) {
#ifdef _WIN32
        const auto from = parent_.base / name_, to = parent_.base / name;
        const bool ok = existing
                            ? ReplaceFileW(to.c_str(), from.c_str(), nullptr, 0, nullptr, nullptr) != 0
                            : MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_WRITE_THROUGH) != 0;
        if (!ok) throw Error("Cannot publish workspace change");
#else
        const auto dir = parent_.fd;
        Info current{};
        if (::fstatat(dir, name_.c_str(), &current, AT_SYMLINK_NOFOLLOW) != 0 ||
            !same(current, staged_, false))
            throw Error("Staged file changed");
        if (!existing) {
            if (::linkat(dir, name_.c_str(), dir, name.c_str(), 0) != 0)
                throw Error("Cannot create workspace file");
            return; // destructor removes the staging name
        }
        if (::renameat(dir, name_.c_str(), dir, name.c_str()) != 0)
            throw Error("Cannot replace workspace file");
#endif
        live_ = false;
    }
};
} // namespace

struct Workspace::Root {
    fs::path path;
    File directory;
    explicit Root(const fs::path& base)
        : path(fs::canonical(base)),
#ifdef _WIN32
          directory(openChecked(path, true)) {
    }
#else
          directory(::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)) {
    }
#endif

    Parent walk(const fs::path& dirs, bool create, const Signal& signal,
                const Parent* expected = nullptr) const {
        Parent result;
#ifdef _WIN32
        result.base = path;
#else
        result.fd = directory.fd;
        Info current{};
        if (::lstat(path.c_str(), &current) != 0 || !same(current, inspect(directory), true))
            throw Error(conflict);
#endif
        for (const auto& part : dirs) {
            checkCancelled(signal);
            const bool known = expected && result.chain.size() < expected->chain.size();
#ifdef _WIN32
            result.base /= part;
            auto handle = openChecked(result.base, true, true);
            if (!handle && !known && create) {
                if (!CreateDirectoryW(result.base.c_str(), nullptr) &&
                    GetLastError() != ERROR_ALREADY_EXISTS)
                    throw Error("Cannot create parent directory");
                handle = openChecked(result.base, true);
            }
            if (!handle) {
                result.complete = false;
                break;
            }
            result.handles.push_back(std::move(handle));
#else
            constexpr int flags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
            int child = ::openat(result.fd, part.c_str(), flags);
            if (child < 0 && errno == ENOENT && !known && create) {
                if (::mkdirat(result.fd, part.c_str(), 0700) != 0 && errno != EEXIST)
                    throw Error("Cannot create parent directory");
                child = ::openat(result.fd, part.c_str(), flags);
            }
            if (child < 0 && errno == ENOENT) {
                result.complete = false;
                break;
            }
            result.handles.emplace_back(child);
            result.fd = child;
#endif
            const auto info = inspect(result.handles.back());
            if (known && !same(expected->chain[result.chain.size()], info, true)) throw Error(conflict);
            result.chain.push_back(info);
        }
        if (expected && !result.complete) throw Error(conflict);
        return result;
    }
};

Workspace::Workspace(const fs::path& root) {
    if (root.empty()) throw std::invalid_argument("Workspace must not be empty");
    root_ = std::make_shared<Root>(root);
}

std::optional<std::string> Workspace::readTextIfPresent(const std::string& input,
                                                        const Signal& signal) const {
    checkCancelled(signal);
    const auto path = relativePath(input);
    return root_->walk(path.parent_path(), false, signal).load(path.filename(), signal).text;
}

std::string Workspace::readText(const std::string& input, const Signal& signal) const {
    auto text = readTextIfPresent(input, signal);
    if (!text) throw Error("Cannot open workspace file");
    return std::move(*text);
}

void Workspace::mutate(const std::string& input, const Signal& signal, const Plan& plan) const {
    checkCancelled(signal);
    const auto path = relativePath(input, true);
    auto key = root_->path / path;
#if defined(_WIN32) || defined(__APPLE__)
    key = fs::u8path(foldAscii(key.u8string()));
#endif
    MutationSlot slot(key, signal);
    const auto dirs = path.parent_path(), name = path.filename();
    const auto original = root_->walk(dirs, false, signal);
    const auto prior = original.load(name, signal);
#ifndef _WIN32
    if (prior.text && ((prior.info.st_mode & 0222) == 0 || (prior.info.st_mode & 07000) != 0 ||
                       prior.info.st_uid != ::geteuid()))
        throw Error("Cannot safely replace this file with current permissions");
#else
    if (prior.text && (prior.info.dwFileAttributes & FILE_ATTRIBUTE_READONLY))
        throw Error("Cannot replace a read-only file");
#endif
    auto next = plan(prior.text);
    checkCancelled(signal);
    validateText(next);
    const auto parent = root_->walk(dirs, true, signal, &original);
    if (!prior.matches(parent.load(name, signal))) throw Error(conflict);
    if (prior.text && next == *prior.text) return;
    StagedFile staged(parent);
    staged.write(next, prior, signal);
    auto latest = root_->walk(dirs, false, signal, &parent);
    if (!prior.matches(latest.load(name, signal))) throw Error(conflict);
    checkCancelled(signal);
    staged.publish(name, prior.text.has_value());
}
} // namespace pi::coding_agent
