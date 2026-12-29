#pragma once

#include <cstddef>

namespace tinyevent::test {
#ifdef TINYEVENT_COUNT_ALLOCATIONS
inline constexpr bool allocation_probe_enabled = true;
// Process-wide C++ allocation requests (not malloc/calloc or kernel allocations).
[[nodiscard]] std::size_t allocation_count() noexcept;
// Fail one allocation on the current test thread after N successful
// requests; no effect on other threads or production builds.
void fail_allocation_after(std::size_t successes) noexcept;
void clear_allocation_failure() noexcept;
[[nodiscard]] bool allocation_failure_fired() noexcept;
#else
inline constexpr bool allocation_probe_enabled = false;
[[nodiscard]] inline std::size_t allocation_count() noexcept { return 0; }
#endif
} // namespace tinyevent::test
