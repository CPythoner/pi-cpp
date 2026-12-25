#pragma once

#include <array>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace pi::coding_agent::detail {
inline constexpr std::size_t maxSessionBytes = 256 * 1024 * 1024;
inline constexpr std::size_t lineLimit = 32 * 1024 * 1024;

struct SessionVersion {
    std::size_t size = 0;
    bool endsWithLf = false;
    std::vector<std::array<unsigned char, 32>> blocks;
};
using Version = std::shared_ptr<const SessionVersion>;
using BlockVisitor = std::function<void(std::string_view)>;

std::string readSessionHeaderLine(const std::filesystem::path& path);
// Sends LF-terminated input to the parser, preserving the actual bytes in the version.
Version readSessionFile(const std::filesystem::path& path, const BlockVisitor& visit);
void verifySessionFile(const std::filesystem::path& path, const SessionVersion& expected);
// A null version means exclusive creation. Verify and append on one locked handle.
Version writeSessionFile(const std::filesystem::path& path, const Version& expected,
                         std::string_view suffix);
} // namespace pi::coding_agent::detail
