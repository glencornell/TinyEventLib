#include <tinyevent/event_loop.hpp>
#include <tinyevent/detail/wait_backend.hpp>

#include <chrono>
#include <cstdint>
#include <ratio>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <memory>
#include <vector>

namespace {

using namespace tinyevent;
using namespace std::chrono_literals;
using clock_type = event_loop::clock_type;
using duration = clock_type::duration;
using time_point = clock_type::time_point;

auto check(bool condition, const char* message) -> void {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

struct test_clock {
    time_point now{};
};

struct timer_backend final : detail::wait_backend {
    explicit timer_backend(test_clock& clock) : clock_(clock) {}

    auto add(registration_id, borrowed_fd, io_events) -> result<void> override { return {}; }
    auto update(registration_id, io_events) -> result<void> override { return {}; }
    auto retire(registration_id) -> result<void> override { return {}; }
    auto attach_wake(borrowed_fd) -> result<void> override { return {}; }
    auto shutdown() noexcept -> void override { closed = true; }

    auto wait_into(detail::wait_deadline deadline, detail::ready_batch& batch)
        -> result<void> override {
        waits.push_back(deadline);
        // Deterministic virtual blocking wait: advance to the requested
        // deadline without wall-clock sleeps or changing the real clock.
        if (!deadline) {
            return std::unexpected(make_error_code(runtime_errc::invalid_state));
        }
        if (*deadline > clock_.now) {
            clock_.now = *deadline;
        }
        batch.clear();
        return {};
    }

    test_clock& clock_;
    std::vector<detail::wait_deadline> waits;
    bool closed{false};
};

struct fixture {
    explicit fixture(loop_config config = {}) {
        auto backend = std::make_unique<timer_backend>(clock);
        waiter = backend.get();
        auto created = detail::event_loop_access::create(config, std::move(backend),
            [this]() noexcept { return clock.now; });
        check(created.has_value(), "create virtual-clock loop");
        loop = std::move(*created);
    }

    test_clock clock;
    timer_backend* waiter{};
    std::unique_ptr<event_loop> loop;
};

auto ordering_and_cancellation() -> void {
    fixture f;
    std::vector<int> order;
    auto past = f.loop->schedule_at(time_point{} - 1ms, [&] { order.push_back(1); });
    auto immediate = f.loop->schedule_after(0ms, [&] { order.push_back(2); });
    auto negative = f.loop->schedule_after(-20ms, [&] { order.push_back(3); });
    auto future = f.loop->schedule_after(5ms, [&] { order.push_back(4); });
    auto cancelled = f.loop->schedule_after(2ms, [] { check(false, "cancelled timer fired"); });
    check(past && immediate && negative && future && cancelled, "schedule one-shots");
    check(cancelled->cancel().has_value(), "cancel earlier deadline");
    check(f.loop->run_once().has_value() && order == std::vector<int>{1, 2, 3},
          "past, immediate and equal-deadline FIFO");
    check(!past->active() && !immediate->active() && !negative->active() && future->active(),
          "one-shot handles retire");
    auto stop = f.loop->schedule_at(time_point{} + 5ms, [&] {
        order.push_back(5);
        check(f.loop->stop().has_value(), "stop from timer");
    });
    check(stop.has_value(), "schedule stopping timer");
    check(f.loop->run().has_value() && order == std::vector<int>{1, 2, 3, 4, 5},
          "wait for next live deadline, then equal-deadline order");
    check(f.waiter->waits.size() == 2 && f.waiter->waits.back() == time_point{} + 5ms &&
          f.waiter->closed, "one blocking wait, cancelled early deadline ignored");
    check(!future->active() && !stop->active(), "stopped timers invalidated");
}

auto periodic_phase_and_restart() -> void {
    fixture f;
    std::vector<time_point> fired;
    auto repeating = f.loop->schedule_every(10ms, [&] {
        fired.push_back(f.clock.now);
        if (fired.size() == 1) {
            f.clock.now += 27ms; // Simulate work delaying the callback's completion.
        } else {
            check(f.loop->stop().has_value(), "stop periodic callback");
        }
    });
    check(repeating.has_value(), "schedule periodic");
    f.clock.now += 9ms;
    check(f.loop->run_once().has_value() && fired.empty(), "no early periodic expiry");
    f.clock.now = time_point{} + 35ms;
    check(f.loop->run_once().has_value() && fired == std::vector<time_point>{time_point{} + 35ms},
          "late expiry coalesces missed periods");
    check(repeating->active(), "recurring handle remains active");
    check(f.loop->run().has_value() &&
          fired == std::vector<time_point>{time_point{} + 35ms, time_point{} + 70ms},
          "phase preserved beyond callback completion; no catch-up");
    check(f.waiter->waits.back() == time_point{} + 70ms && !repeating->active(),
          "periodic next absolute deadline and shutdown");

    fixture restart;
    registration handle;
    int count = 0;
    auto initial = restart.loop->schedule_every(1ms, [&] {
        ++count;
        check(handle.cancel().has_value(), "periodic self cancellation");
    });
    check(initial.has_value(), "self-cancel fixture");
    handle = std::move(*initial);
    const auto old_id = handle.id();
    restart.clock.now += 10ms;
    check(restart.loop->run_once().has_value() && count == 1 && !handle.active(),
          "self cancellation prevents reinsertion");
    auto replacement = restart.loop->schedule_every(2ms, [&] { ++count; });
    check(replacement && replacement->id() != old_id, "restart is a fresh registration");
    restart.clock.now += 1ms;
    check(restart.loop->run_once().has_value() && count == 1, "restart uses new phase");
    restart.clock.now += 1ms;
    check(restart.loop->run_once().has_value() && count == 2, "replacement fires");
    check(replacement->cancel().has_value() && restart.loop->stop().has_value(),
          "cancel replacement");
}

auto budgets_and_reconfiguration() -> void {
    fixture f({.registration_capacity = 2, .timers_per_turn = 1});
    int called = 0;
    auto recurring = f.loop->schedule_every(1ms, [&] { ++called; });
    auto once = f.loop->schedule_after(1ms, [&] { called += 10; });
    check(recurring && once, "timer capacity");
    auto full = f.loop->schedule_after(1ms, [] {});
    check(!full && full.error() == runtime_errc::capacity_exhausted, "timer backpressure");
    f.clock.now += 1ms;
    check(f.loop->run_once().has_value() && called == 1, "timer budget first turn");
    check(f.loop->run_once().has_value() && called == 11, "pending timer next turn");
    auto again = f.loop->schedule_after(0ms, [] { check(false, "task-cancelled timer fired"); });
    check(again.has_value(), "retirement releases capacity");
    check(f.loop->post([&] {
        check(again->cancel().has_value(), "task cancels timer before timer stage");
    }).has_value(), "post cancellation");
    check(f.loop->run_once().has_value() && called == 11 && !again->active(),
          "no dispatch after effective cancellation");
    check(f.loop->stop().has_value() && !recurring->active(), "stop invalidates timer");
}

auto validation_and_overflow() -> void {
    fixture f;
    auto empty = f.loop->schedule_after(1ms, {});
    auto zero = f.loop->schedule_every(0ms, [] {});
    auto negative = f.loop->schedule_every(-1ms, [] {});
    auto nan = f.loop->schedule_after(
        std::chrono::duration<double>{std::numeric_limits<double>::quiet_NaN()}, [] {});
    check(!empty && empty.error() == runtime_errc::invalid_argument &&
          !zero && zero.error() == runtime_errc::invalid_argument &&
          !negative && negative.error() == runtime_errc::invalid_argument &&
          !nan && nan.error() == runtime_errc::invalid_argument,
          "invalid timer callback or nonpositive/NaN interval rejected");
    auto huge = f.loop->schedule_after(std::chrono::hours::max(), [] {});
    auto infinity = f.loop->schedule_every(
        std::chrono::duration<double>{std::numeric_limits<double>::infinity()}, [] {});
    auto absolute = f.loop->schedule_at(
        std::chrono::time_point<clock_type, std::chrono::hours>{std::chrono::hours::max()},
        [] {});
    using huge_period = std::chrono::duration<int, std::ratio<std::numeric_limits<std::intmax_t>::max()>>;
    auto custom = f.loop->schedule_after(huge_period{1}, [] {});
    check(!custom && custom.error() == runtime_errc::deadline_overflow,
          "valid exotic chrono period does not cause ratio conversion overflow");
    check(!huge && huge.error() == runtime_errc::deadline_overflow &&
          !infinity && infinity.error() == runtime_errc::deadline_overflow &&
          !absolute && absolute.error() == runtime_errc::deadline_overflow,
          "duration and absolute deadline conversions checked");

    int tiny_calls = 0;
    using fractional_tick = std::chrono::duration<double, duration::period>;
    auto small = f.loop->schedule_after(fractional_tick{0.25}, [&] { ++tiny_calls; });
    check(small && f.loop->run_once().has_value() && tiny_calls == 0, "sub-tick delay not early");
    f.clock.now += duration{1};
    check(f.loop->run_once().has_value() && tiny_calls == 1, "sub-tick delay rounded up");
    f.clock.now = time_point::max() - duration{5};
    auto impossible = f.loop->schedule_after(duration{6}, [] {});
    check(!impossible && impossible.error() == runtime_errc::deadline_overflow,
          "relative addition overflow");
    int fired = 0;
    auto near_end = f.loop->schedule_every(duration{2}, [&] { ++fired; });
    check(near_end.has_value(), "near-limit initial period");
    f.clock.now = time_point::max() - duration{1};
    auto outcome = f.loop->run_once();
    check(!outcome && outcome.error() == runtime_errc::deadline_overflow && fired == 1 &&
          !near_end->active() && f.loop->state() == loop_state::stopped,
          "later recurrence overflow typed fail-stop");
    const auto across = detail::next_periodic_deadline(
        time_point::min(), time_point::max() - duration{2}, duration{2});
    check(across == time_point::max() - duration{1}, "full signed clock range safe");
}

auto real_poll_wait() -> void {
    auto created = event_loop::create();
    check(created.has_value(), "real clock/poll loop");
    const auto deadline = clock_type::now() + 1ms;
    bool fired = false;
    auto timer = (*created)->schedule_at(deadline, [&] {
        check(clock_type::now() >= deadline, "real timer not early");
        fired = true;
        check((*created)->stop().has_value(), "stop after real timer");
    });
    check(timer && (*created)->run().has_value() && fired && !timer->active(),
          "real poll deadline integration");
}

} // namespace

auto main() -> int {
    ordering_and_cancellation();
    periodic_phase_and_restart();
    budgets_and_reconfiguration();
    validation_and_overflow();
    real_poll_wait();
}
