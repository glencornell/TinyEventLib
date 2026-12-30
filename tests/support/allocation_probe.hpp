#pragma once

#include <cstddef>

namespace tinyevent::test {
#ifdef TINYEVENT_COUNT_ALLOCATIONS
inline constexpr bool allocation_probe_enabled = true;
// Process-wide C++ allocation requests (not malloc/calloc or kernel allocations).
[[nodiscard]] auto allocation_count() noexcept -> std::size_t;
// Fail one allocation on the current test thread after N successful
// requests; no effect on other threads or production builds.
auto fail_allocation_after(std::size_t successes) noexcept -> void;
auto clear_allocation_failure() noexcept -> void;
[[nodiscard]] auto allocation_failure_fired() noexcept -> bool;
#else
inline constexpr bool allocation_probe_enabled = false;
[[nodiscard]] inline auto allocation_count() noexcept -> std::size_t { return 0; }
#endif
} // namespace tinyevent::test
