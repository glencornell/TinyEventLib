#include <tinyevent/tv.hpp>

#include <expected>
#include <functional>
#include <memory>
#include <stop_token>
#include <system_error>
#include <thread>
#include <type_traits>

namespace tinyevent {
struct test_namespace_marker {};
}
static_assert(std::is_same_v<tv::test_namespace_marker, tinyevent::test_namespace_marker>);

int main() {
    std::expected<int, std::error_code> initial{41};
    auto value = initial.transform([](int n) { return n + 1; });
    std::move_only_function<int()> callback{[p = std::make_unique<int>(42)] { return *p; }};
    std::jthread worker([](std::stop_token) {});
    return value && *value == std::invoke_r<int>(callback) ? 0 : 1;
}
