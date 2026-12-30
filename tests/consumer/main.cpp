// Independent package consumer: no access to private headers or test hooks.
#include <tinyevent/event_loop.hpp>
#include <tinyevent/event_loop_thread.hpp>
#include <tinyevent/linux/signal_service.hpp>
#include <tinyevent/tv.hpp>

#include <array>
#include <chrono>
#include <concepts>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace {
static_assert(std::same_as<tv::event_loop, tinyevent::event_loop>);

template<typename T>
auto checked(tv::result<T> result) -> T {
    if (!result) {
        throw std::system_error(result.error());
    }
    return std::move(*result);
}

auto checked(tv::result<void> result) -> void {
    if (!result) {
        throw std::system_error(result.error());
    }
}

auto require(bool condition) -> void {
    if (!condition) {
        throw std::runtime_error("consumer invariant failed");
    }
}

auto exercise(tv::backend_kind backend) -> void {
    using namespace std::chrono_literals;
    int fds[2]{};
    require(::pipe2(fds, O_NONBLOCK | O_CLOEXEC) == 0);
    auto first = tv::unique_fd::adopt(fds[0]);
    if (!first) {
        (void)::close(fds[0]);
        (void)::close(fds[1]);
        throw std::system_error(first.error());
    }
    auto second = tv::unique_fd::adopt(fds[1]);
    if (!second) {
        (void)::close(fds[1]);
        throw std::system_error(second.error());
    }
    auto reader = std::move(*first);
    auto writer = std::move(*second);

    bool posted = false, read = false, fired = false, signaled = false;
    auto loop = checked(tv::event_loop::create({
        .task_capacity = 4, .registration_capacity = 4,
        .backend = backend, .profile = tv::runtime_profile::bounded}));
    const std::array managed{SIGUSR1};
    auto signals = checked(tv::signal_service::create(*loop, managed));
    auto signal = checked(signals->subscribe(SIGUSR1, [&](int signo) {
        require(signo == SIGUSR1);
        signaled = true;
        checked(loop->stop());
    }));
    auto watch = checked(loop->watch(reader.borrow(), tv::io_events::readable,
        [&](tv::io_events events) {
            require(tv::any(events & tv::io_events::readable));
            char byte{};
            require(::read(reader.native_handle(), &byte, 1) == 1 && byte == 'x');
            read = true;
        }));
    // The worker is started only after the signal mask is coordinated.
    auto worker = checked(tv::event_loop_thread::start({.backend = backend},
        [sender = loop->sender(), &posted](tv::event_loop&) {
            return sender.post([&posted] { posted = true; });
        }));
    require(::write(writer.native_handle(), "x", 1) == 1);
    auto timer = checked(loop->schedule_after(0ms, [&] {
        require(posted && read);
        fired = true;
        require(std::raise(SIGUSR1) == 0);
    }));
    checked(loop->run());
    checked(worker->request_stop());
    checked(worker->join());
    checked(signals->close());
    require(posted && read && fired && signaled &&
            !signal.active() && !watch.active() && !timer.active());
    require(::fcntl(reader.native_handle(), F_GETFD) != -1);
    checked(reader.reset());
    checked(writer.reset());
}
} // namespace

auto main(int argc, char** argv) -> int {
    try {
        require(argc == 2);
        const std::string_view name{argv[1]};
        require(name == "poll" || name == "epoll");
        exercise(name == "poll" ? tv::backend_kind::poll : tv::backend_kind::epoll);
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << "Package consumer: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
