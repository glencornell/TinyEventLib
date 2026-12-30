#pragma once

#include <tinyevent/result.hpp>

#include <functional>
#include <new>
#include <type_traits>
#include <utility>

namespace tinyevent::detail {

// Internal callback boundary. Never invoke an empty wrapper and never permit
// a user callback exception to unwind through registry or dispatch state.
template<typename... Args>
[[nodiscard]] auto invoke_callback(
    std::move_only_function<void(Args...)>& callback,
    std::type_identity_t<Args>... args) -> result<void>
{
    if (!callback) {
        return std::unexpected(make_error_code(runtime_errc::invalid_argument));
    }
    try {
        std::invoke_r<void>(callback, std::forward<Args>(args)...);
        return {};
    } catch (const std::bad_alloc&) {
        return std::unexpected(make_error_code(runtime_errc::allocation_failed));
    } catch (...) {
        return std::unexpected(make_error_code(runtime_errc::callback_failed));
    }
}

} // namespace tinyevent::detail
