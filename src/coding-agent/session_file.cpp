#include "session_file.hpp"

#include <algorithm>
#include <stdexcept>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace pi::coding_agent::detail {
namespace {
using Path = std::filesystem::path;
enum class Access { Read, Create, Append };

[[noreturn]] void fail() { throw std::runtime_error("session file inaccessible, busy or unsafe"); }

class File {
  public:
    File(const File&) = delete;
    File& operator=(const File&) = delete;
#ifdef _WIN32
    File(const Path& path, Access access) {
        if (path.relative_path().native().find(L':') != std::wstring::npos) fail();
        // Deny write/delete sharing throughout the comparison and append.
        handle =
            CreateFileW(path.c_str(), GENERIC_READ | (access == Access::Read ? 0 : GENERIC_WRITE),
                        FILE_SHARE_READ, nullptr, access == Access::Create ? CREATE_NEW : OPEN_EXISTING,
                        FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (handle == INVALID_HANDLE_VALUE) fail();
    }
    ~File() { CloseHandle(handle); }

    std::size_t size() const {
        BY_HANDLE_FILE_INFORMATION info{};
        if (GetFileType(handle) != FILE_TYPE_DISK || !GetFileInformationByHandle(handle, &info) ||
            (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
            info.nNumberOfLinks != 1 || info.nFileSizeHigh != 0)
            fail();
        return info.nFileSizeLow;
    }
    std::size_t read(char* data, std::size_t count) const {
        DWORD n = 0;
        if (!ReadFile(handle, data, static_cast<DWORD>(count), &n, nullptr)) fail();
        return n;
    }
    void append(const std::string& bytes) const {
        LARGE_INTEGER end{};
        if (!SetFilePointerEx(handle, end, nullptr, FILE_END)) fail();
        std::size_t offset = 0;
        while (offset < bytes.size()) {
            DWORD n = 0;
            if (!WriteFile(handle, bytes.data() + offset, static_cast<DWORD>(bytes.size() - offset), &n,
                           nullptr) ||
                !n)
                fail();
            offset += n;
        }
        if (!FlushFileBuffers(handle)) fail();
    }

  private:
    HANDLE handle;
#else
    File(const Path& path, Access access) {
        int flags = O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;
        flags |= access == Access::Read ? O_RDONLY : O_RDWR | O_APPEND;
        if (access == Access::Create) flags |= O_CREAT | O_EXCL;
        fd = ::open(path.c_str(), flags, 0600);
        if (fd < 0) fail();
        if (flock(fd, (access == Access::Read ? LOCK_SH : LOCK_EX) | LOCK_NB) != 0) {
            ::close(fd);
            fail();
        }
    }
    ~File() { ::close(fd); }

    std::size_t size() const {
        struct stat info {};
        if (fstat(fd, &info) || !S_ISREG(info.st_mode) || info.st_nlink != 1 ||
            info.st_uid != geteuid() || info.st_size < 0)
            fail();
        return static_cast<std::size_t>(info.st_size);
    }
    std::size_t read(char* data, std::size_t count) const {
        ssize_t n;
        do {
            n = ::read(fd, data, count);
        } while (n < 0 && errno == EINTR);
        if (n < 0) fail();
        return static_cast<std::size_t>(n);
    }
    void append(const std::string& bytes) const {
        std::size_t offset = 0;
        while (offset < bytes.size()) {
            auto n = ::write(fd, bytes.data() + offset, bytes.size() - offset);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) fail();
            offset += static_cast<std::size_t>(n);
        }
        if (fsync(fd)) fail();
    }

  private:
    int fd;
#endif
};

std::string contents(const File& file) {
    auto size = file.size();
    if (size > maxSessionBytes) throw std::runtime_error("session exceeds 32 MiB");
    std::string bytes(size, '\0');
    for (std::size_t offset = 0; offset < size;) {
        auto n = file.read(bytes.data() + offset, size - offset);
        if (!n) fail();
        offset += n;
    }
    return bytes;
}
} // namespace

// Discovery only needs the first nonblank line. Apply the same handle checks
// as a full open, even when the body is too large or damaged to resume.
std::string readSessionHeaderLine(const Path& path) {
    File file(path, Access::Read);
    auto remaining = std::min(file.size(), maxSessionBytes);
    std::string line;
    char buffer[4096];
    while (remaining) {
        const auto n = file.read(buffer, std::min(remaining, sizeof(buffer)));
        if (!n) fail();
        remaining -= n;
        for (std::size_t i = 0; i < n; ++i) {
            if (buffer[i] != '\n') {
                line.push_back(buffer[i]);
            } else {
                if (line.find_first_not_of(" \t\r") != std::string::npos) return line;
                line.clear();
            }
        }
    }
    return line;
}

std::string readSessionFile(const Path& path) { return contents(File(path, Access::Read)); }

void writeSessionFile(const Path& path, const std::string& expected, const std::string& suffix) {
    if (suffix.size() > maxSessionBytes - expected.size())
        throw std::runtime_error("session exceeds 32 MiB");
    File file(path, expected.empty() ? Access::Create : Access::Append);
    if (contents(file) != expected) throw std::runtime_error("session changed; reopen before appending");
    file.append(suffix);
}
} // namespace pi::coding_agent::detail
