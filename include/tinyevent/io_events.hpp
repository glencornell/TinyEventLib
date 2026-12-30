#pragma once

#include <cstdint>
#include <functional>
#include <utility>

namespace tinyevent {

// Request readable, writable, and/or priority. Error, hangup, and invalid
// are reports, not interests. An empty interest still reports terminal events.
enum class io_events : std::uint8_t {
    none = 0,
    readable = 1,
    writable = 2,
    priority = 4,
    error = 8,
    hangup = 16,
    invalid = 32,
};

[[nodiscard]] constexpr auto operator|(io_events left, io_events right) noexcept -> io_events {
    return static_cast<io_events>(std::to_underlying(left) | std::to_underlying(right));
}

[[nodiscard]] constexpr auto operator&(io_events left, io_events right) noexcept -> io_events {
    return static_cast<io_events>(std::to_underlying(left) & std::to_underlying(right));
}

constexpr auto operator|=(io_events& left, io_events right) noexcept -> io_events& {
    return left = left | right;
}

[[nodiscard]] constexpr auto any(io_events events) noexcept -> bool {
    return events != io_events::none;
}

using io_callback = std::move_only_function<void(io_events)>;

} // namespace tinyevent
