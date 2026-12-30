#include <tinyevent/event_loop_thread.hpp>
#include <tinyevent/tv.hpp>

#include <cstdlib>
#include <iostream>
#include <memory>
#include <string_view>

namespace {
auto run(tv::backend_kind backend) -> tv::result<void> {
    // Captured state outlives the worker; the controller reads it after join.
    int value = 0;
    tv::result<void> stopped;
    auto worker = tv::event_loop_thread::start({.backend = backend});
    if (!worker) {
        return std::unexpected(worker.error());
    }

    auto sender = (*worker)->sender();
    // The controller submits to a different owner thread. The task itself
    // requests stop after completing; stopping immediately after post could
    // discard work the worker has not yet claimed.
    if (auto posted = sender.post([sender, payload = std::make_unique<int>(42), &value, &stopped] {
            value = *payload;
            stopped = sender.request_stop();
        }); !posted) {
        return posted;
    }
    if (auto joined = (*worker)->join(); !joined) {
        return joined;
    }
    if (!stopped) {
        return stopped;
    }
    if (value != 42) {
        return std::unexpected(tv::make_error_code(tv::runtime_errc::invalid_state));
    }
    std::cout << "Worker dispatched value: " << value << "; joined\n";
    return {};
}
} // namespace

auto main(int argc, char** argv) -> int {
    const auto name = argc > 1 ? std::string_view{argv[1]} : "poll";
    if (argc > 2 || (name != "poll" && name != "epoll")) {
        std::cerr << "Usage: tinyevent_worker_submission [poll|epoll]\n";
        return EXIT_FAILURE;
    }
    if (auto result = run(name == "poll" ? tv::backend_kind::poll : tv::backend_kind::epoll);
        !result) {
        std::cerr << result.error().message() << '\n';
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
