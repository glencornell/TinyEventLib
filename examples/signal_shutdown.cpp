#include <tinyevent/event_loop.hpp>
#include <tinyevent/linux/signal_service.hpp>
#include <tinyevent/tv.hpp>

#include <array>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <string_view>
#include <utility>

namespace {
auto run(tv::backend_kind backend) -> tv::result<void> {
    auto created = tv::event_loop::create({.backend = backend});
    if (!created) {
        return std::unexpected(created.error());
    }
    auto loop = std::move(*created);
    const std::array managed{SIGINT, SIGTERM};
    auto signals = tv::signal_service::create(*loop, managed);
    if (!signals) {
        return std::unexpected(signals.error());
    }
    tv::result<void> stopped;
    auto on_signal = [&](int) { stopped = loop->stop(); };
    auto interrupt = (*signals)->subscribe(SIGINT, on_signal);
    auto terminate = (*signals)->subscribe(SIGTERM, on_signal);
    if (!interrupt) {
        return std::unexpected(interrupt.error());
    }
    if (!terminate) {
        return std::unexpected(terminate.error());
    }

    std::cout << "Waiting for Ctrl-C or SIGTERM" << std::endl;
    const auto dispatched = loop->run();
    // Single-threaded demo: no worker remains to join before mask restoration.
    const auto closed = (*signals)->close();
    if (!closed) {
        return closed;
    }
    if (!dispatched) {
        return dispatched;
    }
    if (!stopped) {
        return stopped;
    }
    std::cout << "Stopped\n";
    return {};
}
} // namespace

auto main(int argc, char** argv) -> int {
    const auto name = argc > 1 ? std::string_view{argv[1]} : "poll";
    if (argc > 2 || (name != "poll" && name != "epoll")) {
        std::cerr << "Usage: tinyevent_signal_shutdown [poll|epoll]\n";
        return EXIT_FAILURE;
    }
    if (auto result = run(name == "poll" ? tv::backend_kind::poll : tv::backend_kind::epoll);
        !result) {
        std::cerr << result.error().message() << '\n';
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
