#include "session_file.hpp"

#include <algorithm>
#include <stdexcept>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __APPLE__
#include <CommonCrypto/CommonDigest.h>
#else
#include <openssl/sha.h>
#endif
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
    void append(std::string_view bytes) const {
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
    void append(std::string_view bytes) const {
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

constexpr std::size_t blockSize = 64 * 1024;
using Digest = std::array<unsigned char, 32>;

Digest fingerprint(std::string_view block) {
    Digest digest{};
#ifdef _WIN32
    auto* input = reinterpret_cast<PUCHAR>(const_cast<char*>(block.data()));
    if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, input, static_cast<ULONG>(block.size()),
                   digest.data(), static_cast<ULONG>(digest.size())) < 0) fail();
#elif defined(__APPLE__)
    if (!CC_SHA256(block.data(), static_cast<CC_LONG>(block.size()), digest.data())) fail();
#else
    if (!SHA256(reinterpret_cast<const unsigned char*>(block.data()), block.size(), digest.data())) fail();
#endif
    return digest;
}

[[noreturn]] void changed() { throw std::runtime_error("session changed; reopen before appending"); }

// Fill each logical block even on short reads. Only the final block may be partial.
void readBlocks(const File& file, std::size_t size, const BlockVisitor& visit) {
    std::vector<char> buffer(blockSize);
    for (auto remaining = size; remaining;) {
        const auto want = std::min(remaining, blockSize);
        for (std::size_t offset = 0; offset < want;) {
            const auto n = file.read(buffer.data() + offset, want - offset);
            if (!n) fail();
            offset += n;
        }
        visit({buffer.data(), want});
        remaining -= want;
    }
    if (file.size() != size) changed();
}

void verify(const File& file, const SessionVersion& expected, std::string* tail) {
    if (file.size() != expected.size) changed();
    std::size_t index = 0;
    readBlocks(file, expected.size, [&](std::string_view block) {
        if (fingerprint(block) != expected.blocks.at(index++)) changed();
        if (tail && block.size() < blockSize) tail->assign(block);
    });
}
} // namespace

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
                if (line.size() >= lineLimit - 1) throw std::runtime_error("session line too large");
                line.push_back(buffer[i]);
            } else {
                if (line.find_first_not_of(" \t\r") != std::string::npos) return line;
                line.clear();
            }
        }
    }
    return line;
}

Version readSessionFile(const Path& path, const BlockVisitor& visit) {
    File file(path, Access::Read);
    auto version = std::make_shared<SessionVersion>();
    version->size = file.size();
    if (version->size > maxSessionBytes) throw std::runtime_error("session exceeds 256 MiB");
    readBlocks(file, version->size, [&](std::string_view block) {
        version->blocks.push_back(fingerprint(block));
        version->endsWithLf = block.back() == '\n';
        visit(block);
    });
    // Flush the final unterminated record while the read lock is still held.
    // The virtual delimiter is never included in the file fingerprint.
    if (version->size && !version->endsWithLf) visit("\n");
    return version;
}

void verifySessionFile(const Path& path, const SessionVersion& expected) {
    verify(File(path, Access::Read), expected, nullptr);
}

Version writeSessionFile(const Path& path, const Version& expected, std::string_view suffix) {
    if (suffix.empty() || suffix.size() > maxSessionBytes - (expected ? expected->size : 0))
        throw std::runtime_error("invalid session size or exceeds 256 MiB");
    File file(path, expected ? Access::Append : Access::Create);
    auto next = std::make_shared<SessionVersion>();
    std::string tail;
    if (expected) {
        verify(file, *expected, &tail);
        *next = *expected;
    } else if (file.size() != 0) {
        changed();
    }
    // Replace only the last partial block. No historical payload is retained.
    auto rest = suffix;
    if (!tail.empty()) {
        const auto n = std::min(blockSize - tail.size(), rest.size());
        tail.append(rest.data(), n);
        next->blocks.back() = fingerprint(tail);
        rest.remove_prefix(n);
    }
    while (!rest.empty()) {
        const auto block = rest.substr(0, blockSize);
        next->blocks.push_back(fingerprint(block));
        rest.remove_prefix(block.size());
    }
    next->size += suffix.size();
    next->endsWithLf = suffix.back() == '\n';
    file.append(suffix);
    return next;
}
} // namespace pi::coding_agent::detail
