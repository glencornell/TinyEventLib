#include <tinyevent/event_loop_thread.hpp>
#include <tinyevent/linux/signal_service.hpp>

#include <array>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <latch>
#include <memory>
#include <new>
#include <pthread.h>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <unistd.h>

namespace {
using namespace tinyevent;
using namespace std::chrono_literals;

static_assert(!std::is_copy_constructible_v<event_loop_thread>);
static_assert(!std::is_move_constructible_v<event_loop_thread>);

auto check(bool condition, const char* message) -> void {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

auto start(loop_config config, loop_initializer init = {}) -> std::unique_ptr<event_loop_thread> {
    auto owner = event_loop_thread::start(config, std::move(init));
    check(owner.has_value(), "start worker");
    return std::move(*owner);
}

auto owner_affinity(backend_kind kind) -> void {
    const auto controller = std::this_thread::get_id();
    std::thread::id worker_id;
    auto worker = start({.backend = kind}, [&](event_loop& loop) -> result<void> {
        worker_id = std::this_thread::get_id();
        check(worker_id != controller && loop.state() == loop_state::ready,
              "initialize on new loop owner");
        return {};
    });
    check(worker_id != std::thread::id{}, "initializer completed before handle publication");
    bool called = false;
    auto sender = worker->sender();
    // Keep a borrowed pointer only for testing affinity guards; the controller
    // does not destroy the wrapper until join has synchronized completion.
    check(sender.post([&] {
        check(std::this_thread::get_id() == worker_id, "callback on worker");
        const auto self_join = worker->join();
        const auto self_stop = worker->request_stop();
        check(!self_join && self_join.error() == runtime_errc::wrong_thread &&
              !self_stop && self_stop.error() == runtime_errc::wrong_thread,
              "reject worker control operations and self-join");
        called = true;
        check(sender.request_stop().has_value(), "stop via producer capability");
    }).has_value(), "post to running worker");
    check(worker->join().has_value() && called && worker->join().has_value(),
          "join synchronizes callback and caches outcome");
    check(worker->request_stop().has_value(), "idempotent stop after join");
    worker.reset();
    auto expired = sender.post([] {});
    check(!expired && expired.error() == runtime_errc::stopped &&
          sender.request_stop().has_value(), "sender outlives owner");
}

auto idle_shutdown(backend_kind kind) -> void {
    // Repeatedly exercise both sides of the wake-before/wake-during-wait race.
    for (int i = 0; i < 20; ++i) {
        auto owner = start({.backend = kind});
        std::latch processed{1};
        check(owner->sender().post([&] { processed.count_down(); }).has_value(),
              "idle marker accepted");
        processed.wait();
        check(owner->request_stop().has_value() && owner->request_stop().has_value() &&
              owner->join().has_value(), "explicit idle stop and join");
    }
    submission_handle retained;
    {
        auto owner = start({.backend = kind});
        retained = owner->sender();
        // No explicit stop: the jthread destructor must wake its blocked loop.
    }
    auto rejected = retained.post([] {});
    check(!rejected && rejected.error() == runtime_errc::stopped,
          "RAII teardown stops and joins");
}

auto failures(backend_kind kind) -> void {
    auto invalid = event_loop_thread::start({.task_capacity = 0, .backend = kind});
    check(!invalid && invalid.error() == runtime_errc::invalid_argument,
          "invalid loop configuration returned to starter");
    auto rejected = event_loop_thread::start({.backend = kind}, [](event_loop&) -> result<void> {
        return std::unexpected(std::make_error_code(std::errc::permission_denied));
    });
    check(!rejected && rejected.error() == std::errc::permission_denied,
          "initializer error preserved");
    auto caught = event_loop_thread::start({.backend = kind}, [](event_loop&) -> result<void> {
        throw std::runtime_error("initialization");
    });
    check(!caught && caught.error() == runtime_errc::callback_failed,
          "initializer exception translated");
    auto exhausted = event_loop_thread::start({.backend = kind}, [](event_loop&) -> result<void> {
        throw std::bad_alloc{};
    });
    check(!exhausted && exhausted.error() == runtime_errc::allocation_failed,
          "initializer allocation failure translated");
    auto stopped = event_loop_thread::start({.backend = kind}, [](event_loop& loop) {
        return loop.stop();
    });
    check(!stopped && stopped.error() == runtime_errc::invalid_state,
          "initializer must leave loop ready");

    auto worker = start({.backend = kind});
    check(worker->sender().post([] { throw std::runtime_error("dispatch"); }).has_value(),
          "accept throwing callback");
    auto failed = worker->join();
    auto repeated = worker->join();
    check(!failed && failed.error() == runtime_errc::callback_failed &&
          !repeated && repeated.error() == failed.error(), "run failure returned and cached");
}

struct owned_setup {
    explicit owned_setup(bool& done) : destroyed(done) {}
    ~owned_setup() {
        check(!timer.active(), "loop retired timer before destroying initializer resources");
        destroyed = true;
    }
    registration timer;
    int count{42};
    bool& destroyed;
};

auto initializer_lifetime(backend_kind kind) -> void {
    bool called = false;
    bool destroyed = false;
    auto owner = start({.backend = kind},
        [state = std::make_unique<owned_setup>(destroyed), &called](event_loop& loop) mutable
            -> result<void> {
            auto timer = loop.schedule_after(0ms, [raw = state.get(), &loop, &called] {
                check(raw->count == 42, "move-only initializer retains callback state");
                called = true;
                check(loop.stop().has_value(), "stop from initializer-installed timer");
            });
            if (!timer) {
                return std::unexpected(timer.error());
            }
            state->timer = std::move(*timer);
            return {};
        });
    check(owner->join().has_value() && called && destroyed, "owner teardown precedes join");
}

auto independent_loops(backend_kind kind) -> void {
    std::thread::id first_id, second_id;
    auto first = start({.backend = kind}, [&](event_loop&) -> result<void> {
        first_id = std::this_thread::get_id();
        return {};
    });
    auto second = start({.backend = kind}, [&](event_loop&) -> result<void> {
        second_id = std::this_thread::get_id();
        return {};
    });
    check(first_id != second_id, "independent owner threads");
    auto old = first->sender();
    check(first->request_stop().has_value() && first->join().has_value(),
          "stop first loop independently");
    bool called = false;
    auto sender = second->sender();
    check(sender.post([&] {
        check(std::this_thread::get_id() == second_id, "other loop still operational");
        called = true;
        check(sender.request_stop().has_value(), "stop second loop");
    }).has_value(), "second still accepting");
    check(second->join().has_value() && called, "second loop joined");
    // Restart is a new owner, never resurrection of a stopped loop or handle.
    auto restarted = start({.backend = kind});
    auto fresh = restarted->sender();
    auto stale = old.post([] {});
    check(!stale && stale.error() == runtime_errc::stopped, "old sender remains stopped");
    check(fresh.post([fresh] { check(fresh.request_stop().has_value(), "restart stop"); }).has_value()
          && restarted->join().has_value(), "new owner operational");
}

auto current_mask() -> sigset_t {
    sigset_t mask{};
    check(::pthread_sigmask(SIG_SETMASK, nullptr, &mask) == 0, "read signal mask");
    return mask;
}

auto signal_coordination(backend_kind kind) -> void {
    auto coordinator = event_loop::create({.backend = kind});
    check(coordinator.has_value(), "create coordinating loop");
    const auto baseline = current_mask();
    const std::array managed{SIGUSR1, SIGTERM};
    auto service = signal_service::create(**coordinator, managed);
    check(service.has_value(), "prepare process signal mask before workers");
    const auto controller = std::this_thread::get_id();
    int delivered = 0;
    auto subscription = (*service)->subscribe(SIGUSR1, [&](int signal) {
        check(signal == SIGUSR1 && std::this_thread::get_id() == controller,
              "signal delivered on designated owner");
        ++delivered;
    });
    check(subscription.has_value(), "subscribe signal");
    auto worker = start({.backend = kind}, [](event_loop&) -> result<void> {
        const auto inherited = current_mask();
        check(::sigismember(&inherited, SIGUSR1) == 1 &&
              ::sigismember(&inherited, SIGTERM) == 1, "jthread inherited managed mask");
        return {};
    });
    std::latch sent{1};
    check(worker->sender().post([&] {
        check(::kill(::getpid(), SIGUSR1) == 0, "process-directed signal from worker");
        sent.count_down();
    }).has_value(), "submit signal-producing callback");
    sent.wait();
    check((*coordinator)->run_once().has_value() && delivered == 1, "coordinated signal delivery");
    check(worker->request_stop().has_value() && worker->join().has_value(),
          "join worker before restoring process signal mask");
    check((*service)->close().has_value(), "close coordinator");
    const auto restored = current_mask();
    for (int signal = 1; signal < NSIG; ++signal) {
        check(::sigismember(&restored, signal) == ::sigismember(&baseline, signal),
              "exact coordinating thread mask restored");
    }
}
} // namespace

auto main() -> int {
    for (auto backend : {backend_kind::poll, backend_kind::epoll}) {
        owner_affinity(backend);
        idle_shutdown(backend);
        failures(backend);
        initializer_lifetime(backend);
        independent_loops(backend);
        signal_coordination(backend);
    }
}
