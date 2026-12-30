#pragma once

#include <expected>
#include <system_error>
#include <type_traits>

namespace tinyevent {

template<typename T = void>
using result = std::expected<T, std::error_code>;

// Values are part of the public error contract; do not renumber.
enum class runtime_errc {
    invalid_argument = 1,
    invalid_registration = 2,
    capacity_exhausted = 3,
    stopping = 4,
    stopped = 5,
    unsupported_operation = 6,
    wrong_thread = 7,
    reentrant_dispatch = 8,
    callback_failed = 9,
    allocation_failed = 10,
    invalid_state = 11,
    deadline_overflow = 12
};

[[nodiscard]] auto runtime_error_category() noexcept -> const std::error_category&;
[[nodiscard]] auto make_error_code(runtime_errc error) noexcept -> std::error_code;

// Pass a saved errno value from immediately after a failed syscall.
[[nodiscard]] inline auto system_error_from_errno(int error) noexcept -> std::error_code {
    return {error, std::generic_category()};
}

} // namespace tinyevent

template<>
struct std::is_error_code_enum<tinyevent::runtime_errc> : std::true_type {};
