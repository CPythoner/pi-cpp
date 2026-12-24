#pragma once

namespace pi::agent {

// Controls how many queued messages are injected at one queue drain point.
//
// - OneAtATime: drain and inject only the oldest queued message, leaving the
//   rest for later drain points.
// - All: drain and inject every queued message at that point.
enum class QueueMode {
    OneAtATime,
    All,
};

} // namespace pi::agent
