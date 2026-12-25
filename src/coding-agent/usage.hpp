#pragma once

#include <pi/coding-agent/session.hpp>

namespace pi::coding_agent::usage_detail {
std::int64_t add(std::int64_t a, std::int64_t b);
std::size_t estimate(const SessionEntry& entry);
std::int64_t usage(const SessionEntry& entry);
} // namespace pi::coding_agent::usage_detail
