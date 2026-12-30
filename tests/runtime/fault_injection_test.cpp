#include <tinyevent/event_loop.hpp>
#include <tinyevent/linux/signal_service.hpp>
#include "allocation_probe.hpp"
#include "syscall_faults.hpp"

#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <iostream>
#include <memory>
#include <pthread.h>
#include <sys/epoll.h>
#include <unistd.h>
#include <utility>

namespace {
using namespace tinyevent;
namespace fault = tinyevent::test::fault;
using fault::call;
using fault::effect;

auto check(bool condition, const char* message) -> void {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

template<typename T>
auto take(result<T> value) -> T {
    check(value.has_value(), "expected success");
    return std::move(*value);
}

template<typename T>
auto injected_error(const result<T>& value, std::error_code error, const char* message) -> void {
    check(fault::fired() && !value && value.error() == error, message);
    fault::clear();
}

struct pipe_pair { unique_fd reader, writer; };
auto make_pipe() -> pipe_pair {
    int descriptors[2]{};
    check(::pipe2(descriptors, O_CLOEXEC | O_NONBLOCK) == 0, "pipe fixture");
    return {take(unique_fd::adopt(descriptors[0])), take(unique_fd::adopt(descriptors[1]))};
}

auto current_mask() -> sigset_t {
    sigset_t mask{};
    check(::pthread_sigmask(SIG_SETMASK, nullptr, &mask) == 0, "read signal mask");
    return mask;
}
auto same_mask(const sigset_t& expected) -> void {
    const auto actual = current_mask();
    for (int signal = 1; signal < NSIG; ++signal) {
        check(::sigismember(&actual, signal) == ::sigismember(&expected, signal),
              "exact signal mask restored");
    }
}

auto descriptor_errors() -> void {
    int descriptors[2]{};
    check(::pipe2(descriptors, O_CLOEXEC | O_NONBLOCK) == 0, "raw pipe");
    fault::arm(call::fcntl, EINTR, descriptors[0], F_GETFD);
    auto reader = unique_fd::adopt(descriptors[0]);
    check(reader && fault::fired() && fault::matches() == 2, "adopt retries interrupted F_GETFD");
    fault::clear();
    fault::arm(call::close, EINTR, descriptors[0]);
    auto interrupted = reader->reset();
    check(!interrupted && interrupted.error() == system_error_from_errno(EINTR) &&
          !*reader && !fault::is_open(descriptors[0]) && fault::matches() == 1,
          "Linux close EINTR releases ownership without retry");
    check(reader->reset().has_value() && fault::matches() == 1, "reset is idempotent");
    fault::clear();
    fault::arm(call::fcntl, EIO, descriptors[1], F_GETFD);
    injected_error(unique_fd::adopt(descriptors[1]), system_error_from_errno(EIO),
                   "adoption failure preserves caller ownership");
    check(fault::is_open(descriptors[1]) && ::close(descriptors[1]) == 0, "caller closes raw fd");
}

auto startup_errors() -> void {
    fault::reset_observations();
    fault::arm(call::epoll_create1, EMFILE);
    injected_error(event_loop::create({.backend = backend_kind::epoll}),
                   system_error_from_errno(EMFILE), "epoll creation failure");

    fault::reset_observations();
    fault::arm(call::eventfd, ENFILE);
    injected_error(event_loop::create({.backend = backend_kind::epoll}),
                   system_error_from_errno(ENFILE), "wake creation failure");
    check(fault::epoll_fd() >= 0 && !fault::is_open(fault::epoll_fd()), "epoll cleaned after wake failure");

    fault::reset_observations();
    fault::arm(call::fcntl, EIO, fault::any_value, F_GETFD);
    injected_error(event_loop::create(), system_error_from_errno(EIO), "eventfd adoption failure");
    check(fault::event_fd() >= 0 && !fault::is_open(fault::event_fd()), "unadopted eventfd closed");

    fault::reset_observations();
    fault::arm(call::fcntl, EIO, fault::any_value, F_GETFD);
    injected_error(event_loop::create({.backend = backend_kind::epoll}),
                   system_error_from_errno(EIO), "epoll adoption failure");
    check(fault::epoll_fd() >= 0 && !fault::is_open(fault::epoll_fd()), "unadopted epoll fd closed");

    fault::reset_observations();
    fault::arm(call::epoll_ctl, ENOSPC, fault::any_value, EPOLL_CTL_ADD);
    injected_error(event_loop::create({.backend = backend_kind::epoll}),
                   system_error_from_errno(ENOSPC), "attach private wake failure");
    check(fault::event_fd() >= 0 && fault::epoll_fd() >= 0 &&
          !fault::is_open(fault::event_fd()) && !fault::is_open(fault::epoll_fd()) &&
          fault::closed_before(fault::epoll_fd(), fault::event_fd()),
          "failed setup closes backend before its borrowed wake descriptor");
}

auto epoll_mutation_errors() -> void {
    auto pipe = make_pipe();
    auto loop = take(event_loop::create({.registration_capacity = 2, .backend = backend_kind::epoll}));
    const int borrowed = pipe.reader.native_handle();
    int calls = 0;
    auto callback = [&](io_events events) {
        check(any(events & io_events::readable), "previous mask retained");
        ++calls;
    };
    fault::arm(call::epoll_ctl, ENOSPC, borrowed, EPOLL_CTL_ADD);
    injected_error(loop->watch(pipe.reader.borrow(), io_events::readable, callback),
                   system_error_from_errno(ENOSPC), "first watch ADD failure");
    auto primary = take(loop->watch(pipe.reader.borrow(), io_events::readable, callback));
    fault::arm(call::epoll_ctl, EIO, borrowed, EPOLL_CTL_MOD);
    injected_error(loop->watch(pipe.reader.borrow(), io_events::writable, [](io_events) {}),
                   system_error_from_errno(EIO), "duplicate watch MOD failure rolls back");
    auto second = take(loop->watch(pipe.reader.borrow(), io_events::readable, callback));
    fault::arm(call::epoll_ctl, EIO, borrowed, EPOLL_CTL_MOD);
    injected_error(loop->update_watch(primary, io_events::none), system_error_from_errno(EIO),
                   "update failure preserves old interest");
    fault::arm(call::epoll_ctl, EBUSY, borrowed, EPOLL_CTL_MOD);
    injected_error(loop->unwatch(second), system_error_from_errno(EBUSY),
                   "duplicate retirement failure preserves subscription");
    check(second.active() && ::write(pipe.writer.native_handle(), "x", 1) == 1 &&
          loop->run_once().has_value() && calls == 2, "both subscriptions still operable");
    check(loop->unwatch(second).has_value() && loop->run_once().has_value() && calls == 3,
          "retry duplicate retirement");
    fault::arm(call::epoll_ctl, EIO, borrowed, EPOLL_CTL_DEL);
    injected_error(loop->unwatch(primary), system_error_from_errno(EIO), "last-watch DEL failure");
    check(primary.active(), "failed unwatch does not cancel live handle");
    check(primary.cancel().has_value(), "logical cancellation");
    fault::arm(call::epoll_ctl, EIO, borrowed, EPOLL_CTL_DEL);
    injected_error(loop->run_once(), system_error_from_errno(EIO), "retirement error causes fail-stop");
    check(loop->state() == loop_state::stopped && !primary.active() &&
          fault::is_open(borrowed) && !fault::is_open(fault::epoll_fd()) &&
          !fault::is_open(fault::event_fd()), "failed retirement preserves borrow and closes owned fds");
}

struct destructor_check {
    int& count;
    int wake;
    int backend;
    bool must_be_closed;
    destructor_check(int& c, int w = -1, int b = -1, bool closed = false)
        : count(c), wake(w), backend(b), must_be_closed(closed) {}
    ~destructor_check() {
        ++count;
        if (must_be_closed) {
            check(!fault::is_open(wake) && !fault::is_open(backend),
                  "owned descriptors close before callback captures");
        }
    }
};

auto wake_errors(backend_kind backend) -> void {
    auto loop = take(event_loop::create({.task_capacity = 1, .backend = backend}));
    const auto sender = loop->sender();
    const int wake = fault::event_fd();
    int invoked = 0, destroyed = 0;
    fault::arm(call::write, EIO, wake);
    injected_error(sender.post([&, owned = std::make_unique<destructor_check>(destroyed)] {
        (void)owned; ++invoked;
    }), system_error_from_errno(EIO), "wake write failure rejects task");
    check(destroyed == 1 && invoked == 0, "failed publication destroys capture");
    fault::arm(call::write, 0, wake, fault::any_value, effect::short_transfer);
    injected_error(sender.post([&] { ++invoked; }), std::make_error_code(std::errc::io_error),
                   "short wake write rejects task");
    fault::arm(call::write, EINTR, wake);
    check(sender.post([&] { ++invoked; }).has_value() && fault::matches() == 2,
          "wake write retries EINTR and reuses capacity");
    fault::clear();
    fault::arm(call::read, EINTR, wake);
    check(loop->run_once().has_value() && fault::matches() == 2 && invoked == 1, "wake read retries EINTR");
    fault::clear();
    fault::arm(call::write, EAGAIN, wake, fault::any_value, effect::ready_then_eagain);
    check(sender.post([&] { ++invoked; }).has_value() && fault::fired(),
          "already pending wake is success");
    fault::clear();
    check(loop->run_once().has_value() && invoked == 2, "pending wake dispatch");
    fault::arm(call::write, EIO, wake);
    injected_error(sender.request_stop(), system_error_from_errno(EIO), "stop wake error is observable");
    auto rejected = sender.post([] {});
    check(!rejected && rejected.error() == runtime_errc::stopping &&
          sender.request_stop().has_value() && loop->run().has_value(),
          "stop admission stays closed; caller can retry wake");
}

auto wake_read_failure(backend_kind backend, effect behavior) -> void {
    auto pipe = make_pipe();
    auto loop = take(event_loop::create({.backend = backend}));
    const int wake = fault::event_fd();
    const int epoll = backend == backend_kind::epoll ? fault::epoll_fd() : -1;
    int destroyed = 0, calls = 0;
    auto watch = take(loop->watch(pipe.reader.borrow(), io_events::readable,
        [&, owned = std::make_unique<destructor_check>(destroyed, wake, epoll, true)](io_events) {
            (void)owned; ++calls;
        }));
    auto timer = take(loop->schedule_after(std::chrono::seconds{0},
        [&, owned = std::make_unique<destructor_check>(destroyed, wake, epoll, true)] {
            (void)owned; ++calls;
        }));
    check(loop->post([&, owned = std::make_unique<destructor_check>(destroyed, wake, epoll, true)] {
        (void)owned; ++calls;
    }).has_value(), "queue pending work");
    fault::arm(call::read, EIO, wake, fault::any_value, behavior);
    injected_error(loop->run_once(), std::make_error_code(std::errc::io_error),
                   "drain failure preserves typed error");
    check(calls == 0 && destroyed == 3 && !watch.active() && !timer.active() &&
          loop->state() == loop_state::stopped && fault::is_open(pipe.reader.native_handle()),
          "exceptional stop discards work and retires registrations");
}

auto signal_setup_errors() -> void {
    const auto baseline = current_mask();
    const std::array managed{SIGUSR1};
    auto loop = take(event_loop::create({.registration_capacity = 1, .backend = backend_kind::epoll}));
    for (const auto operation : {call::pthread_sigmask, call::signalfd, call::fcntl, call::epoll_ctl}) {
        fault::reset_observations();
        const int command = operation == call::pthread_sigmask ? SIG_BLOCK :
                            operation == call::fcntl ? F_GETFD :
                            operation == call::epoll_ctl ? EPOLL_CTL_ADD : fault::any_value;
        fault::arm(operation, EIO, fault::any_value, command);
        injected_error(signal_service::create(*loop, managed), system_error_from_errno(EIO),
                       "signal setup failure returns typed error");
        same_mask(baseline);
        check(!fault::is_open(fault::signal_fd()), "partial signalfd cleaned");
        auto recovered = take(signal_service::create(*loop, managed));
        check(recovered->close().has_value() && loop->run_once().has_value(), "coordinator and capacity reusable");
        same_mask(baseline);
    }
    auto service = take(signal_service::create(*loop, managed));
    const int signal_fd = fault::signal_fd();
    const auto installed = current_mask();
    fault::arm(call::epoll_ctl, EIO, signal_fd, EPOLL_CTL_DEL);
    injected_error(service->close(), system_error_from_errno(EIO), "signal detach failure observable");
    check(fault::is_open(signal_fd), "failed signal detach retains descriptor ownership");
    same_mask(installed);
    fault::arm(call::pthread_sigmask, EINVAL, fault::any_value, SIG_SETMASK);
    injected_error(service->close(), system_error_from_errno(EINVAL), "mask restoration failure observable");
    check(!fault::is_open(signal_fd), "descriptor closed despite mask restore error");
    auto competing = signal_service::create(*loop, managed);
    check(!competing && competing.error() == runtime_errc::invalid_state,
          "coordinator retained until restore succeeds");
    check(service->close().has_value(), "mask restoration retry");
    same_mask(baseline);
    check(loop->run_once().has_value(), "retire cancelled internal watch");
    auto recovered = take(signal_service::create(*loop, managed));
    check(recovered->close().has_value(), "coordinator released after restoration");
    same_mask(baseline);
}

auto signal_read_errors(backend_kind backend, effect behavior) -> void {
    const auto baseline = current_mask();
    const std::array managed{SIGUSR1};
    auto loop = take(event_loop::create({.backend = backend}));
    auto service = take(signal_service::create(*loop, managed));
    const int signal_fd = fault::signal_fd();
    int delivered = 0;
    auto subscription = take(service->subscribe(SIGUSR1, [&](int) { ++delivered; }));
    check(::raise(SIGUSR1) == 0, "first blocked signal");
    fault::arm(call::read, EINTR, signal_fd);
    check(loop->run_once().has_value() && delivered == 1 && fault::matches() >= 2,
          "signalfd retries EINTR");
    fault::clear();
    check(::raise(SIGUSR1) == 0, "second blocked signal");
    fault::arm(call::read, EIO, signal_fd, fault::any_value, behavior);
    injected_error(loop->run_once(), std::make_error_code(std::errc::io_error),
                   "signalfd read error fail-stop");
    check(delivered == 1 && loop->state() == loop_state::stopped &&
          service->close().has_value() && !subscription.active() && !fault::is_open(signal_fd),
          "failed signal read closes cleanly");
    same_mask(baseline);
}
#ifdef TINYEVENT_COUNT_ALLOCATIONS
// Sweep every reached allocation site until the first non-failing attempt.
// Each attempt is isolated; no allocator override is linked under sanitizers.
template<typename Attempt>
auto sweep_allocations(Attempt&& attempt) -> void {
    for (std::size_t index = 0; index < 128; ++index) {
        if (!attempt(index)) {
            check(index != 0, "sweep exercised at least one allocation failure");
            return;
        }
    }
    check(false, "allocation sweep did not reach a successful attempt");
}

auto allocation_failures(backend_kind backend) -> void {
    sweep_allocations([&](std::size_t index) {
        fault::reset_observations();
        test::fail_allocation_after(index);
        auto created = event_loop::create({.task_capacity = 3, .registration_capacity = 3,
                                           .backend = backend, .profile = runtime_profile::bounded});
        test::clear_allocation_failure();
        const bool fired = test::allocation_failure_fired();
        if (fired) {
            check(!created && created.error() == runtime_errc::allocation_failed,
                  "typed allocation failure during startup");
        } else {
            check(created.has_value(), "startup succeeds after final allocation site");
            created->reset();
        }
        check(!fault::is_open(fault::event_fd()) && !fault::is_open(fault::epoll_fd()),
              "startup allocation rollback closes private descriptors");
        return fired;
    });
    auto pipe = make_pipe();
    auto loop = take(event_loop::create({.registration_capacity = 1, .backend = backend}));
    sweep_allocations([&](std::size_t index) {
        io_callback callback{[](io_events) {}};
        test::fail_allocation_after(index);
        auto watched = loop->watch(pipe.reader.borrow(), io_events::readable, std::move(callback));
        test::clear_allocation_failure();
        const bool fired = test::allocation_failure_fired();
        if (fired) {
            check(!watched && watched.error() == runtime_errc::allocation_failed, "watch allocation failure");
            auto retry = loop->watch(pipe.reader.borrow(), io_events::readable, [](io_events) {});
            check(retry && loop->unwatch(*retry).has_value(), "failed watch releases capacity immediately");
        } else {
            check(watched.has_value() && loop->unwatch(*watched).has_value(), "watch recovered");
        }
        auto recovered = loop->run_once();
        check(recovered.has_value(), "failed watch rollback remains dispatchable");
        return fired;
    });
    sweep_allocations([&](std::size_t index) {
        task callback{[] {}};
        test::fail_allocation_after(index);
        auto scheduled = loop->schedule_after(std::chrono::hours{1}, std::move(callback));
        test::clear_allocation_failure();
        const bool fired = test::allocation_failure_fired();
        if (fired) {
            check(!scheduled && scheduled.error() == runtime_errc::allocation_failed, "timer allocation failure");
            auto retry = loop->schedule_after(std::chrono::hours{1}, [] {});
            check(retry && retry->cancel().has_value(), "failed timer releases capacity immediately");
        } else {
            check(scheduled && scheduled->cancel().has_value(), "timer recovered");
        }
        check(loop->run_once().has_value(), "timer rollback remains dispatchable");
        return fired;
    });
    const auto baseline = current_mask();
    const std::array managed{SIGUSR1};
    sweep_allocations([&](std::size_t index) {
        fault::reset_observations();
        test::fail_allocation_after(index);
        auto service = signal_service::create(*loop, managed);
        test::clear_allocation_failure();
        const bool fired = test::allocation_failure_fired();
        if (fired) {
            check(!service && service.error() == runtime_errc::allocation_failed, "signal setup allocation failure");
        } else {
            check(service && (*service)->close().has_value(), "signal service recovered");
        }
        check(!fault::is_open(fault::signal_fd()) && loop->run_once().has_value(),
              "signal allocation rollback releases fd and watch");
        same_mask(baseline);
        return fired;
    });
    auto service = take(signal_service::create(*loop, managed, {.subscription_capacity = 1}));
    sweep_allocations([&](std::size_t index) {
        signal_callback callback{[](int) {}};
        test::fail_allocation_after(index);
        auto subscription = service->subscribe(SIGUSR1, std::move(callback));
        test::clear_allocation_failure();
        const bool fired = test::allocation_failure_fired();
        if (fired) {
            check(!subscription && subscription.error() == runtime_errc::allocation_failed,
                  "signal subscription allocation failure");
        } else {
            check(subscription && subscription->cancel().has_value(), "signal subscription recovered");
        }
        return fired;
    });
    check(service->close().has_value(), "close after allocation sweep");
    same_mask(baseline);
}
#endif
} // namespace

auto main() -> int {
    descriptor_errors();
    startup_errors();
    epoll_mutation_errors();
    signal_setup_errors();
    for (const auto backend : {backend_kind::poll, backend_kind::epoll}) {
        wake_errors(backend);
        wake_read_failure(backend, effect::fail);
        wake_read_failure(backend, effect::short_transfer);
        signal_read_errors(backend, effect::consume_then_fail);
        signal_read_errors(backend, effect::short_transfer);
#ifdef TINYEVENT_COUNT_ALLOCATIONS
        allocation_failures(backend);
#endif
    }
}
