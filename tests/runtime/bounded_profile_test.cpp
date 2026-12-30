#include <tinyevent/detail/linux/epoll_backend.hpp>
#include <tinyevent/detail/linux/poll_backend.hpp>
#include <tinyevent/event_loop_thread.hpp>
#include <tinyevent/linux/signal_service.hpp>
#include "allocation_probe.hpp"

#include <array>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <iostream>
#include <limits>
#include <semaphore>
#include <unistd.h>

namespace {
using namespace tinyevent;
using namespace std::chrono_literals;
using test::allocation_count;

auto check(bool condition, const char* message) -> void {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

template<typename T>
auto take(result<T> value) -> T {
    check(value.has_value(), "setup result");
    return std::move(*value);
}

auto no_allocations(std::size_t before, const char* message) -> void {
    if constexpr (test::allocation_probe_enabled) {
        check(allocation_count() == before, message);
    }
}

auto verify_probe() -> void {
    if constexpr (test::allocation_probe_enabled) {
        auto before = allocation_count();
        // Explicit calls cannot be replaced with stack-only new expressions.
        void* regular = ::operator new(8);
        void* aligned = ::operator new[](128, std::align_val_t{64});
        ::operator delete(regular);
        ::operator delete[](aligned, std::align_val_t{64});
        check(allocation_count() == before + 2, "allocation probe observes scalar and aligned array new");
    }
}

struct pipe_pair {
    unique_fd read, write;
};

auto make_pipe() -> pipe_pair {
    int fds[2]{};
    check(::pipe2(fds, O_CLOEXEC | O_NONBLOCK) == 0, "pipe");
    return {take(unique_fd::adopt(fds[0])), take(unique_fd::adopt(fds[1]))};
}

auto mixed_dispatch(backend_kind backend) -> void {
    auto first = make_pipe();
    auto second = make_pipe();
    // Deterministic timer progression using a real backend in nonblocking
    // turns. Include duplicate watches and a batch larger than turn budget.
    // Keep the injected clock's nonblocking deadlines in the actual past.
    auto now = event_loop::clock_type::time_point::min();
    auto waiter = backend == backend_kind::poll ? detail::make_poll_backend()
                                                : detail::make_epoll_backend();
    auto loop = take(detail::event_loop_access::create(
        {.task_capacity = 3, .tasks_per_turn = 1, .registration_capacity = 3,
         .readiness_per_turn = 1, .timers_per_turn = 1, .backend = backend,
         .profile = runtime_profile::bounded},
        take(std::move(waiter)), [&]() noexcept { return now; }));
    int io_calls = 0, timers = 0, one_shots = 0, tasks = 0;
    auto watch_a = take(loop->watch(first.read.borrow(), io_events::readable, [&](io_events events) {
        check(any(events & io_events::readable), "readiness");
        ++io_calls;
        auto rejected = loop->watch(first.read.borrow(), io_events::readable, [](io_events) {});
        check(!rejected && rejected.error() == runtime_errc::unsupported_operation,
              "callback cannot register after sealing");
    }));
    auto watch_b = take(loop->watch(first.read.borrow(), io_events::readable, [&](io_events) {
        ++io_calls;
    }));
    auto watch_c = take(loop->watch(second.read.borrow(), io_events::readable, [&](io_events) {
        ++io_calls;
    }));
    auto overflow_watch = loop->watch(second.read.borrow(), io_events::readable, [](io_events) {});
    check(!overflow_watch && overflow_watch.error() == runtime_errc::capacity_exhausted,
          "watch capacity before run");

    auto once = take(loop->schedule_after(0ms, [&] { ++one_shots; }));
    auto periodic = take(loop->schedule_every(1ms, [&] { ++timers; }));
    auto cancelled = take(loop->schedule_after(1ms, [] { check(false, "cancelled timer"); }));
    auto overflow_timer = loop->schedule_after(1ms, [] {});
    check(!overflow_timer && overflow_timer.error() == runtime_errc::capacity_exhausted,
          "independent timer capacity");
    check(cancelled.cancel().has_value(), "cancel before seal");

    // Large move-only-function storage may allocate during construction.
    // Construct outside measurement, then transfer ownership without new.
    task ready_task = [value = std::array<int, 256>{}, &tasks] {
        check(value.front() == 0, "large preconstructed callable");
        ++tasks;
    };

    const auto before = allocation_count();
    const auto sender = loop->sender();
    check(sender.post(std::move(ready_task)).has_value(), "preconstructed task accepted");
    check(sender.post([&] { ++tasks; }).has_value() && sender.post([&] { ++tasks; }).has_value(),
          "fill task queue");
    auto full = sender.post([] {});
    check(!full && full.error() == runtime_errc::capacity_exhausted, "bounded queue overflow");
    check(::write(first.write.native_handle(), "a", 1) == 1 &&
          ::write(second.write.native_handle(), "b", 1) == 1, "ready descriptors");

    // First dispatch is measured, no hidden warm-up. Snapshot survives
    // across budget-limited turns, including duplicate fd fan-out.
    for (int turn = 0; turn < 3; ++turn) {
        now += 1ms;
        check(loop->run_once().has_value(), "bounded turn");
    }
    check(io_calls == 3 && tasks == 3 && one_shots == 1 && timers == 2,
          "mixed work and timer rescheduling");
    char byte{};
    check(::read(first.read.native_handle(), &byte, 1) == 1 &&
          ::read(second.read.native_handle(), &byte, 1) == 1, "drain fixtures");
    // Sealing is permanent even when run_once has returned to ready.
    auto late_timer = loop->schedule_after(0ms, [] {});
    auto late_watch = loop->watch(second.read.borrow(), io_events::readable, [](io_events) {});
    check(!late_timer && late_timer.error() == runtime_errc::unsupported_operation &&
          !late_watch && late_watch.error() == runtime_errc::unsupported_operation,
          "no new registrations after first run_once");
    const std::array managed{SIGUSR1};
    auto late_service = signal_service::create(*loop, managed);
    check(!late_service && late_service.error() == runtime_errc::unsupported_operation,
          "no service creation after seal");
    auto changed = loop->update_watch(watch_a, io_events::none);
    check(changed.has_value(), "interest update remains permitted");
    check(loop->unwatch(watch_b).has_value() && loop->unwatch(watch_c).has_value(),
          "unwatch and duplicate retirement");
    check(second.read.reset().has_value(), "close after unwatch");
    for (int turn = 0; turn < 100; ++turn) {
        check(sender.post([&] { ++tasks; }).has_value(), "recycle queue storage");
        now += 1ms;
        check(loop->run_once().has_value(), "recycled task, periodic timer");
    }
    check(tasks == 103 && timers == 102 && !once.active(), "all tasks and timers dispatched");
    check(periodic.cancel().has_value(), "cancel periodic");
    check(loop->run_once().has_value() && loop->stop().has_value(), "retire and stop");
    check(!watch_a.active() && !periodic.active(), "terminal invalidation");
    no_allocations(before, "mixed library-owned dispatch made an allocation");
}

auto signal_dispatch(backend_kind backend) -> void {
    auto loop = take(event_loop::create({.backend = backend, .profile = runtime_profile::bounded}));
    const std::array signals{SIGUSR1};
    auto service = take(signal_service::create(*loop, signals, {.subscription_capacity = 2}));
    int delivered = 0;
    auto first = take(service->subscribe(SIGUSR1, [&](int) {
        ++delivered;
        auto late = service->subscribe(SIGUSR1, [](int) {});
        check(!late && late.error() == runtime_errc::unsupported_operation, "sealed subscriptions");
    }));
    auto second = take(service->subscribe(SIGUSR1, [&](int) { delivered += 10; }));
    auto overflow = service->subscribe(SIGUSR1, [](int) {});
    check(!overflow && overflow.error() == runtime_errc::capacity_exhausted, "subscription capacity");

    const auto before = allocation_count();
    for (int i = 0; i < 25; ++i) {
        check(::raise(SIGUSR1) == 0 && loop->run_once().has_value(), "signal dispatch");
    }
    check(delivered == 275, "both subscriptions receive each signal");
    check(second.cancel().has_value(), "cancel subscription");
    check(::raise(SIGUSR1) == 0 && loop->run_once().has_value() && delivered == 276,
          "cancelled subscription excluded");
    check(loop->stop().has_value() && service->close().has_value(), "signal shutdown");
    check(!first.active() && !second.active(), "subscriptions invalidated");
    no_allocations(before, "signal snapshot or shutdown allocated");
}

auto worker_dispatch(backend_kind backend) -> void {
    auto worker = take(event_loop_thread::start(
        {.task_capacity = 1, .backend = backend, .profile = runtime_profile::bounded}));
    auto sender = worker->sender();
    std::binary_semaphore done{0};
    int calls = 0;
    // The worker can begin waiting immediately after start. Count only
    // steady-state work, including the final cooperative wake and join.
    const auto before = allocation_count();
    for (int i = 0; i < 100; ++i) {
        check(sender.post([&] {
            ++calls;
            done.release();
        }).has_value(), "cross-thread bounded submission");
        done.acquire();
    }
    check(worker->request_stop().has_value() && worker->join().has_value() &&
          calls == 100, "bounded worker stop");
    no_allocations(before, "cross-thread wake or task queue allocated");
}

struct reentrant_callable {
    submission_handle& sender;
    int& calls;
    reentrant_callable(submission_handle& s, int& c) noexcept : sender(s), calls(c) {}
    reentrant_callable(reentrant_callable&& other) noexcept : sender(other.sender), calls(other.calls) {
        probe();
    }
    ~reentrant_callable() { probe(); }
    auto operator()() const -> void { ++calls; }
    auto probe() const -> void {
        const auto rejected = sender.post({});
        check(!rejected && (rejected.error() == runtime_errc::invalid_argument ||
                            rejected.error() == runtime_errc::stopping ||
                            rejected.error() == runtime_errc::stopped),
              "callable move/destructor can reenter sender without deadlock");
    }
};

auto reentrant_queue(backend_kind backend) -> void {
    auto loop = take(event_loop::create({.task_capacity = 1, .backend = backend,
                                         .profile = runtime_profile::bounded}));
    auto sender = loop->sender();
    int calls = 0;
    check(sender.post(reentrant_callable{sender, calls}).has_value() &&
          loop->run_once().has_value() && calls == 1, "reentrant callable moved and dispatched");
    check(sender.post(reentrant_callable{sender, calls}).has_value() &&
          loop->stop().has_value() && calls == 1, "reentrant callable discarded outside lock");
}

auto general_admission() -> void {
    auto loop = take(event_loop::create());
    check(loop->run_once().has_value(), "general first dispatch");
    auto timer = loop->schedule_after(0ms, [] {});
    check(timer.has_value(), "general profile allows dynamic registration");
    auto too_large = event_loop::create({.task_capacity = std::numeric_limits<std::size_t>::max()});
    check(!too_large && too_large.error() == runtime_errc::capacity_exhausted,
          "impossible queue capacity rejected");
    auto impossible = event_loop::create({.registration_capacity = std::numeric_limits<std::size_t>::max(),
                                           .profile = runtime_profile::bounded});
    check(!impossible && impossible.error() == runtime_errc::capacity_exhausted,
          "impossible bounded readiness capacity rejected");
}
} // namespace

auto main() -> int {
    verify_probe();
    general_admission();
    for (auto backend : {backend_kind::poll, backend_kind::epoll}) {
        mixed_dispatch(backend);
        signal_dispatch(backend);
        worker_dispatch(backend);
        reentrant_queue(backend);
    }
}
