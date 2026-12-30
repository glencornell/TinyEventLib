#include <tinyevent/event_loop.hpp>
#include <tinyevent/tv.hpp> // Optional; omit to use tinyevent throughout.

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string_view>
#include <utility>

namespace {
auto run(tv::backend_kind backend) -> tv::result<void> {
    using namespace std::chrono_literals;

    int value = 0; // Outlives the event loop and its callbacks.
    tv::result<void> stopped;
    auto created = tv::event_loop::create({.backend = backend});
    if (!created) {
        return std::unexpected(created.error());
    }
    auto loop = std::move(*created);

    // The task owns a move-only capture; it runs on the loop owner.
    if (auto posted = loop->post([payload = std::make_unique<int>(42), &value] {
            value = *payload;
        }); !posted) {
        return posted;
    }

    // Retain the one-shot registration until dispatch completes.
    auto timer = loop->schedule_after(0ms, [&] {
        stopped = loop->stop();
    });
    if (!timer) {
        return std::unexpected(timer.error());
    }
    if (auto dispatched = loop->run(); !dispatched) {
        return dispatched;
    }
    if (!stopped) {
        return stopped;
    }
    if (value != 42 || timer->active()) {
        return std::unexpected(tv::make_error_code(tv::runtime_errc::invalid_state));
    }

    std::cout << "Dispatched value: " << value << '\n';
    return {};
}
} // namespace

auto main(int argc, char** argv) -> int {
    const auto name = argc > 1 ? std::string_view{argv[1]} : "poll";
    if (argc > 2 || (name != "poll" && name != "epoll")) {
        std::cerr << "Usage: tinyevent_quick_start [poll|epoll]\n";
        return EXIT_FAILURE;
    }
    const auto result = run(name == "poll" ? tv::backend_kind::poll : tv::backend_kind::epoll);
    if (!result) {
        std::cerr << result.error().message() << '\n';
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
