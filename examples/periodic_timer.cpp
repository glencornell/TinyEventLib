#include <tinyevent/event_loop.hpp>
#include <tinyevent/tv.hpp>

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string_view>
#include <utility>

namespace {
auto run(tv::backend_kind backend) -> tv::result<void> {
    using namespace std::chrono_literals;
    int ticks = 0;
    tv::result<void> finished;
    tv::registration periodic; // Retain the handle until the loop is done.
    auto created = tv::event_loop::create({.backend = backend});
    if (!created) {
        return std::unexpected(created.error());
    }
    auto loop = std::move(*created);

    auto scheduled = loop->schedule_every(10ms, [&] {
        std::cout << "Tick " << ++ticks << '\n';
        if (ticks == 3) {
            finished = periodic.cancel(); // Safe from the owner callback.
            auto stopped = loop->stop();
            if (finished) {
                finished = stopped;
            }
        }
    });
    if (!scheduled) {
        return std::unexpected(scheduled.error());
    }
    periodic = std::move(*scheduled);
    if (auto dispatched = loop->run(); !dispatched) {
        return dispatched;
    }
    if (!finished) {
        return finished;
    }
    if (ticks != 3 || periodic.active()) {
        return std::unexpected(tv::make_error_code(tv::runtime_errc::invalid_state));
    }
    return {};
}
} // namespace

auto main(int argc, char** argv) -> int {
    const auto name = argc > 1 ? std::string_view{argv[1]} : "poll";
    if (argc > 2 || (name != "poll" && name != "epoll")) {
        std::cerr << "Usage: tinyevent_periodic_timer [poll|epoll]\n";
        return EXIT_FAILURE;
    }
    if (auto result = run(name == "poll" ? tv::backend_kind::poll : tv::backend_kind::epoll);
        !result) {
        std::cerr << result.error().message() << '\n';
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
