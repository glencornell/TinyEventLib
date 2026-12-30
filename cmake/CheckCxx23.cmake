include(CheckCXXSourceCompiles)
include(CMakePushCheckState)

cmake_push_check_state(RESET)
set(CMAKE_REQUIRED_LIBRARIES Threads::Threads)
# Recheck on configuration so changed compiler flags cannot leave stale results.
unset(TINYEVENT_CXX23_LIBRARY_AVAILABLE CACHE)
check_cxx_source_compiles([=[
#include <expected>
#include <functional>
#include <memory>
#include <stop_token>
#include <system_error>
#include <thread>
#include <version>

#if !defined(__cpp_lib_expected) || __cpp_lib_expected < 202211L
#  error "std::expected with C++23 monadic operations is required"
#endif
#if !defined(__cpp_lib_move_only_function) || __cpp_lib_move_only_function < 202110L
#  error "std::move_only_function is required"
#endif
#if !defined(__cpp_lib_jthread) || __cpp_lib_jthread < 201911L
#  error "std::jthread and stop tokens are required"
#endif
#if !defined(__cpp_lib_invoke_r) || __cpp_lib_invoke_r < 202106L
#  error "std::invoke_r is required"
#endif

auto main() -> int {
    std::expected<int, std::error_code> value{42};
    auto transformed = value.transform([](int n) { return n + 1; });
    std::move_only_function<int()> task{[p = std::make_unique<int>(43)] { return *p; }};
    std::jthread worker([](std::stop_token) {});
    return transformed && *transformed == std::invoke_r<int>(task) ? 0 : 1;
}
]=] TINYEVENT_CXX23_LIBRARY_AVAILABLE)
cmake_pop_check_state()

if(NOT TINYEVENT_CXX23_LIBRARY_AVAILABLE)
    message(FATAL_ERROR
        "TinyEventLib requires a C++23 compiler AND standard library with "
        "std::expected (monadic operations), std::move_only_function, "
        "std::jthread/stop_token, and std::invoke_r. "
        "See README.md for the supported toolchain baseline.")
endif()
