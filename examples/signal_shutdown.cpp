#include <tinyevent/event_loop.hpp>
#include <tinyevent/linux/signal_service.hpp>
#include <tinyevent/tv.hpp>

#include <array>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <pthread.h>
#include <string_view>
#include <unistd.h>
#include <utility>

namespace {
auto run(tv::backend_kind backend) -> tv::result<void> {
    // This short-lived demonstration intentionally keeps SIGUSR1 blocked
    // until process exit. If delivery fails, restoring the service's prior
    // mask cannot release our pending self-signal to its default action.
    // Real applications coordinate the mask and quiesce producers at shutdown.
    sigset_t blocked{};
    if (::sigemptyset(&blocked) == -1 || ::sigaddset(&blocked, SIGUSR1) == -1) {
        return std::unexpected(tv::system_error_from_errno(errno));
    }
    if (const int error = ::pthread_sigmask(SIG_BLOCK, &blocked, nullptr); error != 0) {
        return std::unexpected(tv::system_error_from_errno(error));
    }

    bool delivered = false;
    tv::result<void> stopped;
    auto created = tv::event_loop::create({.backend = backend});
    if (!created) {
        return std::unexpected(created.error());
    }
    auto loop = std::move(*created);
    const std::array managed{SIGUSR1};
    // Create the coordinator on the loop owner before creating any workers.
    auto signals = tv::signal_service::create(*loop, managed);
    if (!signals) {
        return std::unexpected(signals.error());
    }
    auto subscription = (*signals)->subscribe(SIGUSR1, [&](int signal) {
        delivered = signal == SIGUSR1;
        stopped = loop->stop();
    });
    if (!subscription) {
        return std::unexpected(subscription.error());
    }

    // A single self-signal makes this example noninteractive and repeatable.
    if (::kill(::getpid(), SIGUSR1) == -1) {
        return std::unexpected(tv::system_error_from_errno(errno));
    }
    const auto dispatched = loop->run();
    // No worker or signal producer remains. Close on the owner, outside
    // dispatch and while the referenced loop still exists.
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
    if (!delivered || subscription->active()) {
        return std::unexpected(tv::make_error_code(tv::runtime_errc::invalid_state));
    }
    std::cout << "SIGUSR1 received; loop stopped and signal service closed\n";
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
