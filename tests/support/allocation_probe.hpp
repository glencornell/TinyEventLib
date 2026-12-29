#pragma once

#include <cstddef>

namespace tinyevent::test {
#ifdef TINYEVENT_COUNT_ALLOCATIONS
inline constexpr bool allocation_probe_enabled = true;
// Process-wide C++ allocation requests (not malloc/calloc or kernel allocations).
[[nodiscard]] std::size_t allocation_count() noexcept;
#else
inline constexpr bool allocation_probe_enabled = false;
[[nodiscard]] inline std::size_t allocation_count() noexcept { return 0; }
#endif
} // namespace tinyevent::test
