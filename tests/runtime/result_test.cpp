#include <tinyevent/detail/callback.hpp>
#include <tinyevent/result.hpp>
#include <tinyevent/task.hpp>

#include <cerrno>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <memory>
#include <new>
#include <stdexcept>
#include <system_error>
#include <type_traits>
#include <utility>

namespace {

auto check(bool condition, const char* message) -> void {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

} // namespace

auto main() -> int {
    using tinyevent::runtime_errc;
    static_assert(std::is_error_code_enum_v<runtime_errc>);
    static_assert(!std::is_copy_constructible_v<tinyevent::task>);

    const std::error_code invalid = runtime_errc::invalid_registration;
    check(invalid == runtime_errc::invalid_registration, "typed comparison failed");
    check(&invalid.category() == &tinyevent::runtime_error_category(), "category identity");
    check(invalid != runtime_errc::capacity_exhausted, "distinct errors collided");
    check(invalid.value() == 2, "stable error value");
    check(tinyevent::system_error_from_errno(EINVAL) == std::errc::invalid_argument,
          "errno category/value not preserved");

    const tinyevent::result<int> success{42};
    const tinyevent::result<int> failure = std::unexpected(invalid);
    check(success && *success == 42, "expected success");
    check(!failure && failure.error() == invalid, "expected failure");
    check(success.transform([](int n) { return n + 1; }).value() == 43,
          "expected transformation");

    int observed = 0;
    tinyevent::task callback{[p = std::make_unique<int>(42), &observed] {
        observed = *p;
    }};
    check(tinyevent::detail::invoke_callback(callback).has_value(), "owned task");
    check(observed == 42, "move-only capture was not called");

    std::move_only_function<void(int)> argument_callback{[&](int n) { observed = n; }};
    check(tinyevent::detail::invoke_callback(argument_callback, 7).has_value(),
          "typed callback");
    check(observed == 7, "typed callback argument");

    tinyevent::task empty;
    auto empty_result = tinyevent::detail::invoke_callback(empty);
    check(!empty_result && empty_result.error() == runtime_errc::invalid_argument,
          "empty task must be rejected");

    tinyevent::task throws{[] { throw std::runtime_error("test"); }};
    auto thrown = tinyevent::detail::invoke_callback(throws);
    check(!thrown && thrown.error() == runtime_errc::callback_failed, "callback failure");

    tinyevent::task fails_allocation{[] { throw std::bad_alloc{}; }};
    auto allocation = tinyevent::detail::invoke_callback(fails_allocation);
    check(!allocation && allocation.error() == runtime_errc::allocation_failed,
          "allocation failure");

    tinyevent::task nonstandard_exception{[] { throw 1; }};
    auto other = tinyevent::detail::invoke_callback(nonstandard_exception);
    check(!other && other.error() == runtime_errc::callback_failed,
          "nonstandard exception");

    return EXIT_SUCCESS;
}
