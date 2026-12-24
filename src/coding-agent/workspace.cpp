#include "workspace.hpp"

#include <array>
#include <cerrno>
#include <utility>
#ifdef _WIN32
#define NOMINMAX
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
constexpr std::size_t maxSize = 1024 * 1024;

void checkCancelled(const ai::CancellationToken& signal) {
    if (signal.requested()) throw Error("Read cancelled");
}

fs::path relativePath(const std::string& input) {
    if (input.empty() || input.find('\0') != std::string::npos ||
        input.find(':') != std::string::npos || input.front() == '/' || input.front() == '\\')
        throw Error("Expected a workspace-relative file path");
    auto path = fs::u8path(input);
    if (path.has_root_path() || !path.has_filename()) throw Error("Invalid workspace path");
    for (const auto& part : path) {
        if (part == "..") throw Error("Parent traversal is not allowed");
#ifdef _WIN32
        if (part != "." && (part.native().back() == L' ' || part.native().back() == L'.'))
            throw Error("Ambiguous Windows path component");
#endif
    }
    return path.lexically_normal();
}

#ifdef _WIN32
struct CloseHandleDeleter {
    void operator()(HANDLE h) const noexcept { CloseHandle(h); }
};
using File = std::unique_ptr<void, CloseHandleDeleter>;

File openChecked(const fs::path& path, bool directory) {
    const auto h = CreateFileW(path.c_str(), directory ? FILE_READ_ATTRIBUTES : GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) throw Error("Cannot open workspace path");
    File file(h);
    BY_HANDLE_FILE_INFORMATION info{};
    if (GetFileType(h) != FILE_TYPE_DISK || !GetFileInformationByHandle(h, &info) ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
        ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) != directory ||
        (!directory && info.nNumberOfLinks != 1))
        throw Error("Expected a regular workspace path without links");
    return file;
}
#else
struct File {
    int fd;
    explicit File(int descriptor) : fd(descriptor) {
        if (fd < 0) throw Error("Cannot open workspace path");
    }
    ~File() { if (fd >= 0) ::close(fd); }
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    File(File&& other) noexcept : fd(std::exchange(other.fd, -1)) {}
};
#endif
} // namespace

struct Workspace::Root {
#ifdef _WIN32
    fs::path path;
    File directory;
    explicit Root(const fs::path& base) : path(fs::canonical(base)), directory(openChecked(path,true)) {}
#else
    File directory;
    explicit Root(const fs::path& base)
        : directory(::open(base.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)) {}
#endif
};

Workspace::Workspace(const fs::path& root) {
    if (root.empty()) throw std::invalid_argument("Workspace must not be empty");
    root_ = std::make_shared<Root>(root);
}

std::string Workspace::readText(const std::string& input, const ai::CancellationToken& signal) const {
    checkCancelled(signal);
    const auto relative = relativePath(input);
    std::vector<File> parents;
#ifdef _WIN32
    // Hold directory handles without FILE_SHARE_DELETE throughout the read.
    auto base = root_->path;
    for (const auto& part : relative.parent_path()) {
        base /= part;
        parents.push_back(openChecked(base, true));
    }
    auto file = openChecked(base / relative.filename(), false);
#else
    int parent = root_->directory.fd;
    for (const auto& part : relative.parent_path()) {
        parents.emplace_back(::openat(parent, part.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
        parent = parents.back().fd;
    }
    // Nonblocking open prevents a FIFO from hanging before the type check.
    File file(::openat(parent, relative.filename().c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    struct stat st{};
    if (::fstat(file.fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_nlink != 1)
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
        if (n == 0) break;
        if (text.size() + static_cast<std::size_t>(n) > maxSize) throw Error("File exceeds 1 MiB");
        text.append(buffer.data(), static_cast<std::size_t>(n));
    }
    if (text.find('\0') != std::string::npos) throw Error("Binary file");
    try {
        // Check the entire input with the same strict UTF-8 encoder used by the wire format.
        (void)nlohmann::json(text).dump();
    } catch (const nlohmann::json::type_error&) {
        throw Error("Expected UTF-8 text");
    }
    checkCancelled(signal);
    return text;
}

} // namespace pi::coding_agent
