#include <tinyevent/event_loop.hpp>
#include <tinyevent/detail/wait_backend.hpp>

#include <cstdlib>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

auto check(bool condition, const char* message) -> void {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

using namespace tinyevent;

struct fake_backend final : detail::wait_backend {
    std::vector<detail::wait_deadline> waits;
    std::error_code error;
    detail::ready_batch next;
    std::vector<registration_id> retired;
    bool closed{false};
    auto wait_into(detail::wait_deadline deadline, detail::ready_batch& batch)
        -> result<void> override {
        waits.push_back(deadline);
        if (error) {
            return std::unexpected(error);
        }
        batch = std::exchange(next, {});
        return {};
    }
    auto add(registration_id, borrowed_fd, io_events) -> result<void> override { return {}; }
    auto update(registration_id, io_events) -> result<void> override { return {}; }
    auto attach_wake(borrowed_fd) -> result<void> override { return {}; }
    auto retire(registration_id id) -> result<void> override { retired.push_back(id); return {}; }
    auto shutdown() noexcept -> void override { closed = true; }
};

} // namespace

auto main() -> int {
    static_assert(!std::is_move_constructible_v<event_loop>);

    auto invalid = event_loop::create({.task_capacity = 0});
    check(!invalid && invalid.error() == runtime_errc::invalid_argument,
          "invalid configuration rejected");

    auto backend = std::make_unique<fake_backend>();
    auto* waits = backend.get();
    auto created = detail::event_loop_access::create(
        {.task_capacity = 2, .tasks_per_turn = 1}, std::move(backend));
    check(created.has_value(), "create loop");
    auto& loop = **created;
    check(loop.state() == loop_state::ready, "initial state");

    std::vector<int> order;
    check(loop.post([&] {
        check(loop.state() == loop_state::running, "running state");
        auto nested = loop.run_once();
        check(!nested && nested.error() == runtime_errc::reentrant_dispatch,
              "nested run rejected");
        order.push_back(1);
        check(loop.post([&] { order.push_back(3); }).has_value(), "post from task");
    }).has_value(), "post first");
    check(loop.post([&] { order.push_back(2); }).has_value(), "post second");
    auto full = loop.post([] {});
    check(!full && full.error() == runtime_errc::capacity_exhausted, "backpressure");

    check(loop.run_once().has_value() && order == std::vector<int>{1}, "first turn budget");
    check(loop.run_once().has_value() && order == std::vector<int>{1, 2}, "FIFO");
    check(loop.run_once().has_value() && order == std::vector<int>{1, 2, 3}, "deferred post");
    check(loop.run_once().has_value(), "empty nonblocking turn");
    check(waits->waits.size() == 4, "one wait per turn");
    for (auto deadline : waits->waits) {
        check(deadline.has_value() && *deadline <= std::chrono::steady_clock::now(),
              "run_once always nonblocking");
    }

    auto empty = loop.post({});
    check(!empty && empty.error() == runtime_errc::invalid_argument, "empty post");
    std::thread other{[&] {
        auto p = loop.post([] {});
        auto s = loop.stop();
        auto r = loop.run();
        auto state = loop.state();
        check(!p && p.error() == runtime_errc::wrong_thread &&
              !s && s.error() == runtime_errc::wrong_thread &&
              !r && r.error() == runtime_errc::wrong_thread &&
              !state && state.error() == runtime_errc::wrong_thread,
              "owner-thread enforcement");
    }};
    other.join();

    check(loop.post([&] {
        order.push_back(4);
        check(loop.stop().has_value(), "stop from callback");
        check(loop.state() == loop_state::stopping, "stopping inside callback");
        auto rejected = loop.post([] {});
        check(!rejected && rejected.error() == runtime_errc::stopping, "stopping admission");
    }).has_value(), "post stop callback");
    check(loop.post([&] { order.push_back(5); }).has_value(), "post pending callback");
    check(loop.run().has_value(), "run exits at stop");
    check(order == std::vector<int>{1, 2, 3, 4}, "drop pending tasks on stop");
    check(loop.state() == loop_state::stopped && loop.stop().has_value(),
          "terminal idempotent stop");
    auto rerun = loop.run();
    check(!rerun && rerun.error() == runtime_errc::stopped, "restart rejected");

    auto failing = event_loop::create();
    check(failing.has_value(), "default loop");
    bool later = false;
    check((*failing)->post([] { throw std::runtime_error{"test"}; }).has_value(), "throwing task");
    check((*failing)->post([&] { later = true; }).has_value(), "later task");
    auto outcome = (*failing)->run();
    check(!outcome && outcome.error() == runtime_errc::callback_failed && !later &&
          (*failing)->state() == loop_state::stopped, "callback fail-stop");

    auto fail_backend = std::make_unique<fake_backend>();
    auto* fail = fail_backend.get();
    fail->error = system_error_from_errno(5);
    auto waiting = detail::event_loop_access::create({}, std::move(fail_backend));
    check(waiting.has_value(), "wait failure fixture");
    auto wait_error = (*waiting)->run();
    check(!wait_error && wait_error.error() == fail->error &&
          fail->waits.size() == 1 && !fail->waits.front() &&
          (*waiting)->state() == loop_state::stopped, "idle indefinite wait and error propagation");

    auto stopped = event_loop::create();
    check(stopped.has_value() && (*stopped)->stop().has_value() &&
          (*stopped)->state() == loop_state::stopped, "stop before run");

    auto movable = event_loop::create();
    check(movable.has_value(), "move-only task loop");
    auto value = std::make_unique<int>(123);
    check((*movable)->post([owned = std::move(value), &movable] {
        check(*owned == 123, "move-only capture");
        check((*movable)->stop().has_value(), "stop move-only callback");
    }).has_value() && (*movable)->run().has_value(), "owning callback");

    // All event categories share the same bounded turn. Keep overflow readiness
    // for the following turn, skip cancelled IDs, and retire before reclamation.
    auto mixed_backend = std::make_unique<fake_backend>();
    auto* source = mixed_backend.get();
    auto mixed = detail::event_loop_access::create(
        {.task_capacity = 4, .tasks_per_turn = 1, .registration_capacity = 4,
         .readiness_per_turn = 1, .timers_per_turn = 1}, std::move(mixed_backend));
    check(mixed.has_value(), "mixed loop");
    using access = detail::event_loop_access;
    std::vector<int> dispatch_order;
    registration first_ready;
    auto first = access::register_ready(**mixed, [&](io_events events) {
        check(events == (io_events::readable | io_events::writable | io_events::priority), "event bits preserved");
        dispatch_order.push_back(20);
        check(first_ready.cancel().has_value(), "self cancel readiness");
    });
    check(first.has_value(), "register readiness");
    first_ready = std::move(*first);
    auto second = access::register_ready(**mixed, [&](io_events) {
        dispatch_order.push_back(21);
    });
    auto cancelled = access::register_ready(**mixed, [&](io_events) {
        check(false, "cancelled readiness invoked");
    });
    check(second.has_value() && cancelled.has_value(), "register more readiness");
    source->next = {{first_ready.id(), io_events::readable | io_events::writable | io_events::priority}, {second->id(), io_events::readable | io_events::error}, {cancelled->id(), io_events::readable}};
    check(cancelled->cancel().has_value(), "cancel before wait");
    const auto due = std::chrono::steady_clock::time_point::min();
    auto first_timer = (*mixed)->schedule_at(due, [&] { dispatch_order.push_back(30); });
    auto second_timer = (*mixed)->schedule_at(due, [&] { dispatch_order.push_back(31); });
    auto cancelled_timer = (*mixed)->schedule_at(due, [] {
        check(false, "cancelled timer invoked");
    });
    check(first_timer && second_timer && cancelled_timer &&
          cancelled_timer->cancel().has_value(), "schedule timers");
    check((*mixed)->post([&] { dispatch_order.push_back(10); }).has_value() &&
          (*mixed)->post([&] { dispatch_order.push_back(11); }).has_value(), "mixed posts");
    check((*mixed)->run_once().has_value() &&
          dispatch_order == std::vector<int>{10, 20, 30}, "one budget for each event class");
    check(!first_ready.active() && !first_timer->active() &&
          second_timer->active(), "one-shot timer and readiness lifetime");
    check((*mixed)->run_once().has_value() &&
          dispatch_order == std::vector<int>{10, 20, 30, 11, 21, 31},
          "overflow work processed fairly next turn");
    check(source->waits.size() == 1, "no wait while pending readiness");
    check((*mixed)->run_once().has_value() && dispatch_order.size() == 6,
          "stale readiness skipped");
    check(source->retired.size() == 2, "backend retired cancelled readiness");
    check((*mixed)->stop().has_value() && !second->active() && source->closed,
          "stop invalidates subscriptions and shuts down backend");

    // A blocking turn uses the earliest timer deadline without periodic polling.
    // A simulated wait failure lets us assert it without sleeping.
    auto deadline_backend = std::make_unique<fake_backend>();
    auto* deadline_source = deadline_backend.get();
    deadline_source->error = system_error_from_errno(5);
    auto deadline_loop = access::create({}, std::move(deadline_backend));
    check(deadline_loop.has_value(), "deadline fixture");
    const auto future = std::chrono::steady_clock::time_point::max();
    auto future_timer = (*deadline_loop)->schedule_at(future, [] {});
    check(future_timer.has_value(), "future deadline");
    auto deadline_result = (*deadline_loop)->run();
    check(!deadline_result && deadline_source->waits.size() == 1 &&
          deadline_source->waits.front() == future && !future_timer->active(),
          "wait uses timer deadline and failure invalidates timers");


    auto batch_loop = event_loop::create({.task_capacity = 4, .tasks_per_turn = 4});
    check(batch_loop.has_value(), "task snapshot loop");
    int snapshot_count = 0;
    check((*batch_loop)->post([&] {
        ++snapshot_count;
        check((*batch_loop)->post([&] { ++snapshot_count; }).has_value(), "post new work");
    }).has_value(), "post snapshot");
    check((*batch_loop)->run_once().has_value() && snapshot_count == 1 &&
          (*batch_loop)->run_once().has_value() && snapshot_count == 2,
          "new task waits until next turn even with spare budget");

    auto timer_failure = event_loop::create();
    check(timer_failure.has_value(), "timer failure loop");
    auto throwing_timer = (*timer_failure)->schedule_at(due, [] { throw 123; });
    auto later_timer = (*timer_failure)->schedule_at(due, [] {
        check(false, "timer dispatched after failure");
    });
    check(throwing_timer && later_timer, "timer failure fixtures");
    auto timer_error = (*timer_failure)->run_once();
    check(!timer_error && timer_error.error() == runtime_errc::callback_failed &&
          !throwing_timer->active() && !later_timer->active(), "timer fail-stop");

    auto throwing_backend = std::make_unique<fake_backend>();
    auto* throwing_source = throwing_backend.get();
    auto io_failure = access::create({}, std::move(throwing_backend));
    check(io_failure.has_value(), "readiness failure loop");
    auto throwing_ready = access::register_ready(**io_failure, [](io_events) {
        throw std::runtime_error{"ready"};
    });
    check(throwing_ready.has_value(), "register throwing readiness callback");
    throwing_source->next = {{throwing_ready->id(), io_events::readable}};
    auto io_error = (*io_failure)->run_once();
    check(!io_error && io_error.error() == runtime_errc::callback_failed &&
          !throwing_ready->active() && throwing_source->closed, "readiness fail-stop");

}
