#pragma once

#include <chrono>
#include <cstdint>

namespace pi::agent::detail {

inline std::int64_t nowMillis() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

} // namespace pi::agent::detail
