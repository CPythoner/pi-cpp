#pragma once

#include <cstddef>
#include <filesystem>
#include <string>

namespace pi::coding_agent::detail {
inline constexpr std::size_t maxSessionBytes = 32 * 1024 * 1024;

std::string readSessionHeaderLine(const std::filesystem::path& path);
std::string readSessionFile(const std::filesystem::path& path);
// Empty expected means exclusive creation. Compare and append on one locked handle.
void writeSessionFile(const std::filesystem::path& path, const std::string& expected,
                      const std::string& suffix);
} // namespace pi::coding_agent::detail
