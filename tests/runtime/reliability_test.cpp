#include <tinyevent/detail/linux/epoll_backend.hpp>
#include <tinyevent/detail/linux/poll_backend.hpp>
#include <tinyevent/event_loop_thread.hpp>
#include <tinyevent/linux/signal_service.hpp>

#include <array>
#include <cerrno>
#include <cstdint>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <exception>
#include <fcntl.h>
#include <iostream>
#include <latch>
#include <memory>
#include <spawn.h>
#include <string_view>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <utility>

extern char** environ;

namespace {
using namespace tinyevent;
using namespace std::chrono_literals;
using clock_type = event_loop::clock_type;

auto check(bool condition, const char* message) -> void {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}
template<typename T>
auto take(result<T> value) -> T {
    check(value.has_value(), "fixture result");
    return std::move(*value);
}

auto virtual_loop(loop_config config, clock_type::time_point& now) -> std::unique_ptr<event_loop> {
    auto backend = config.backend == backend_kind::poll ? detail::make_poll_backend()
                                                        : detail::make_epoll_backend();
    return take(detail::event_loop_access::create(config, take(std::move(backend)),
        [&]() noexcept { return now; }));
}

struct pipe_pair { unique_fd reader, writer; };
auto make_pipe() -> pipe_pair {
    int descriptors[2]{};
    check(::pipe2(descriptors, O_CLOEXEC | O_NONBLOCK) == 0, "pipe fixture");
    return {take(unique_fd::adopt(descriptors[0])), take(unique_fd::adopt(descriptors[1]))};
}

auto descriptor_reuse(backend_kind backend) -> void {
    auto old_pipe = make_pipe();
    // Open replacement endpoints before closing the old reader, so dup3
    // can deterministically assign its same numeric descriptor.
    auto replacement = make_pipe();
    const int original_fd = old_pipe.reader.native_handle();
    auto loop = take(event_loop::create({.registration_capacity = 3,
                                          .readiness_per_turn = 1, .backend = backend}));
    registration first, second, fresh;
    int old_calls = 0, new_calls = 0;
    auto replace = [&](io_events events) {
        check(any(events & io_events::readable) && ++old_calls == 1, "one old event");
        check(loop->unwatch(first).has_value() && loop->unwatch(second).has_value(),
              "synchronous duplicate detachment from callback");
        check(old_pipe.reader.reset().has_value() &&
              ::dup3(replacement.reader.native_handle(), original_fd, O_CLOEXEC) == original_fd,
              "reuse exact fd number only after unregister");
        old_pipe.reader = take(unique_fd::adopt(original_fd));
        fresh = take(loop->watch(old_pipe.reader.borrow(), io_events::readable,
            [&](io_events ready) {
                check(any(ready & io_events::readable), "replacement readiness");
                char byte{};
                check(::read(original_fd, &byte, 1) == 1 && byte == 'n', "replacement payload");
                ++new_calls;
            }));
        check(fresh.id() != first.id() && fresh.id() != second.id() &&
              ::write(replacement.writer.native_handle(), "n", 1) == 1,
              "new registration has fresh identity");
    };
    first = take(loop->watch(old_pipe.reader.borrow(), io_events::readable, replace));
    second = take(loop->watch(old_pipe.reader.borrow(), io_events::readable, replace));
    check(::write(old_pipe.writer.native_handle(), "o", 1) == 1, "old descriptor ready");
    check(loop->run_once().has_value() && old_calls == 1 && new_calls == 0 &&
          !first.active() && !second.active() && fresh.active(), "callback mutates active batch");
    check(loop->run_once().has_value() && old_calls == 1 && new_calls == 0,
          "old buffered event cannot reach reused descriptor");
    check(loop->run_once().has_value() && old_calls == 1 && new_calls == 1,
          "new descriptor fires only on next kernel snapshot");
    check(loop->stop().has_value(), "terminate descriptor fixture");
}

auto bounded_scheduling_stress(backend_kind backend) -> void {
    constexpr std::size_t count = 96;
    struct model_entry {
        int period{};
        int next{};
        int expected{};
        int observed{};
        bool active{true};
    };
    std::array<model_entry, count> model{};
    std::array<registration, count> handles{};
    // Real Linux backends use the actual steady clock for their wait
    // timeout. Keep the injected test timeline far in the past so run_once
    // never accidentally becomes a real wall-clock wait.
    constexpr auto origin = clock_type::time_point::min();
    auto now = origin;
    auto loop = virtual_loop({.registration_capacity = count, .timers_per_turn = 3,
                             .backend = backend, .profile = runtime_profile::bounded}, now);
    // Mix recurring and absolute one-shot timers with different phases.
    for (std::size_t i = 0; i < count; ++i) {
        auto& entry = model[i];
        entry.next = static_cast<int>(i % 11) + 1;
        entry.period = i % 3 == 0 ? 0 : entry.next;
        auto cb = [&, i] {
            check(model[i].active, "cancelled timer invoked");
            ++model[i].observed;
        };
        handles[i] = entry.period == 0
            ? take(loop->schedule_after(std::chrono::milliseconds{entry.next}, cb))
            : take(loop->schedule_every(std::chrono::milliseconds{entry.period}, cb));
        if (i != 0) {
            check(handles[i].id().value > handles[i - 1].id().value, "monotonic registrations");
        }
    }
    auto full = loop->schedule_after(1ms, [] {});
    check(!full && full.error() == runtime_errc::capacity_exhausted, "stress capacity");
    int tick = 0;
    std::uint32_t random = 0x5ab123cdU;
    for (int step = 0; step < 200; ++step) {
        random = random * 1664525U + 1013904223U; // fixed reproducible sequence
        tick += static_cast<int>(random % 7U) + 1;
        now = origin + std::chrono::milliseconds{tick};
        const auto victim = static_cast<std::size_t>((random >> 8U) % count);
        if (step % 3 == 0 && model[victim].active) {
            check(handles[victim].cancel().has_value(), "cancel selected timer");
            model[victim].active = false;
        }
        std::size_t due = 0;
        for (auto& entry : model) {
            if (entry.active && entry.next <= tick) {
                ++entry.expected;
                ++due;
                if (entry.period != 0) {
                    entry.next += ((tick - entry.next) / entry.period + 1) * entry.period;
                }
            }
        }
        // Drain the exact number of budget-limited turns, without moving
        // the injected time within the batch. An extra empty turn detects
        // callbacks that incorrectly catch up missed recurrence intervals.
        std::size_t observed_before = 0;
        for (const auto& entry : model) { observed_before += static_cast<std::size_t>(entry.observed); }
        for (std::size_t turn = 0; turn < (due + 2U) / 3U + 1U; ++turn) {
            check(loop->run_once().has_value(), "stress turn");
            std::size_t observed_after = 0;
            for (const auto& entry : model) { observed_after += static_cast<std::size_t>(entry.observed); }
            check(observed_after - observed_before <= 3U, "timer turn budget");
            observed_before = observed_after;
        }
        for (std::size_t i = 0; i < count; ++i) {
            auto& entry = model[i];
            if (entry.active && entry.period == 0 && entry.next <= tick) { entry.active = false; }
            check(entry.expected == entry.observed && handles[i].active() == entry.active,
                  "timer state and phase agree with independent model");
        }
    }
    check(loop->stop().has_value(), "stress loop stop");
    for (const auto& handle : handles) { check(!handle.active(), "all stress handles invalidated"); }
}

struct lifetime_probe {
    bool& destroyed;
    explicit lifetime_probe(bool& flag) : destroyed(flag) {}
    ~lifetime_probe() { destroyed = true; }
};

auto abandonment_during_claim(backend_kind backend) -> void {
    for (int trial = 0; trial < 25; ++trial) {
        auto now = clock_type::time_point::min();
        auto loop = virtual_loop({.backend = backend, .profile = runtime_profile::bounded}, now);
        std::latch entered{1}, abandoned{1};
        bool destroyed = false;
        int calls = 0;
        auto registration = take(loop->schedule_every(1ms,
            [&, lifetime = std::make_unique<lifetime_probe>(destroyed)] {
                (void)lifetime;
                ++calls;
                entered.count_down();
                abandoned.wait();
                check(!destroyed, "off-owner abandonment does not destroy executing payload");
            }));
        std::jthread producer([owned = std::move(registration), &entered, &abandoned]() mutable {
            entered.wait();
            owned = {}; // Cancellation races an already-claimed owner callback.
            abandoned.count_down();
        });
        now += 1ms;
        check(loop->run_once().has_value() && calls == 1 && destroyed, "retire only after callback returns");
        producer.join();
        now += 1h;
        check(loop->run_once().has_value() && calls == 1, "cancelled recurrence never reinserted");
        check(loop->stop().has_value(), "stop cancellation fixture");
    }
}

auto signal_callback_failure(backend_kind backend) -> void {
    auto loop = take(event_loop::create({.backend = backend}));
    const std::array signals{SIGUSR1};
    auto service = take(signal_service::create(*loop, signals));
    int late = 0;
    auto failing = take(service->subscribe(SIGUSR1, [](int) { throw 1; }));
    auto second = take(service->subscribe(SIGUSR1, [&](int) { ++late; }));
    check(::raise(SIGUSR1) == 0, "signal fixture");
    auto outcome = loop->run_once();
    check(!outcome && outcome.error() == runtime_errc::callback_failed && late == 0 &&
          loop->state() == loop_state::stopped, "signal callback exception fail-stop");
    check(service->close().has_value() && !failing.active() && !second.active(),
          "close after signal callback failure");
}

auto stopped_handoff() -> void {
    auto loop = take(event_loop::create());
    check(loop->stop().has_value(), "terminal stop on owner");
    std::jthread other([owned = std::move(loop)]() mutable { owned.reset(); });
}

constexpr int contract_exit = 86;

auto fatal_scenario(std::string_view mode) -> void {
    std::set_terminate([] { std::_Exit(contract_exit); });
    if (mode == "--foreign-live-loop") {
        auto loop = take(event_loop::create());
        std::jthread worker([owned = std::move(loop)]() mutable { owned.reset(); });
        worker.join();
    } else if (mode == "--recursive-loop") {
        auto loop = take(event_loop::create());
        check(loop->post([&] { loop.reset(); }).has_value(), "recursive destruction fixture");
        (void)loop->run_once();
    } else if (mode == "--foreign-thread-owner") {
        auto owner = take(event_loop_thread::start());
        std::jthread worker([owned = std::move(owner)]() mutable { owned.reset(); });
        worker.join();
    } else if (mode == "--foreign-signal-service") {
        auto loop = take(event_loop::create());
        const std::array signals{SIGUSR1};
        auto service = take(signal_service::create(*loop, signals));
        std::jthread worker([owned = std::move(service)]() mutable { owned.reset(); });
        worker.join();
    }
    std::_Exit(0); // A fatal contract test must never reach this point.
}

auto verify_fatal_contract(char* executable, const char* mode) -> void {
    // Separate process, no intentional undefined behavior in the normal
    // test process, and exact termination-handler exit status (not "any fail").
    char* arguments[]{executable, const_cast<char*>(mode), nullptr};
    pid_t child{};
    check(::posix_spawnp(&child, executable, nullptr, nullptr, arguments, environ) == 0,
          "spawn isolated contract test");
    int status{};
    pid_t waited;
    do { waited = ::waitpid(child, &status, 0); } while (waited < 0 && errno == EINTR);
    check(waited == child && WIFEXITED(status) && WEXITSTATUS(status) == contract_exit, mode);
}
} // namespace

auto main(int argc, char** argv) -> int {
    if (argc == 2) { fatal_scenario(argv[1]); }
    for (const auto mode : {"--foreign-live-loop", "--recursive-loop",
                            "--foreign-thread-owner", "--foreign-signal-service"}) {
        verify_fatal_contract(argv[0], mode);
    }
    for (const auto backend : {backend_kind::poll, backend_kind::epoll}) {
        descriptor_reuse(backend);
        bounded_scheduling_stress(backend);
        abandonment_during_claim(backend);
        signal_callback_failure(backend);
    }
    stopped_handoff();
}
