#include <tinyevent/linux/signal_service.hpp>
#include <tinyevent/detail/wait_backend.hpp>

#include <array>
#include <atomic>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <iostream>
#include <pthread.h>
#include <thread>
#include <unistd.h>

namespace {

using namespace tinyevent;

auto check(bool condition, const char* message) -> void {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

auto current_mask() -> sigset_t {
    sigset_t mask{};
    check(::pthread_sigmask(SIG_SETMASK, nullptr, &mask) == 0, "read current mask");
    return mask;
}

auto present(const sigset_t& mask, int signal) -> bool {
    return ::sigismember(&mask, signal) == 1;
}

auto same_mask(const sigset_t& expected) -> void {
    const auto actual = current_mask();
    for (int signal = 1; signal < NSIG; ++signal) {
        check(::sigismember(&actual, signal) == ::sigismember(&expected, signal),
              "exact signal mask restored");
    }
}

auto make_loop(loop_config config = {}) -> std::unique_ptr<event_loop> {
    auto loop = event_loop::create(config);
    check(loop.has_value(), "create loop");
    return std::move(*loop);
}

auto conformance(backend_kind kind) -> void {
    auto loop = make_loop({.backend = kind});
    const auto baseline = current_mask();
    const std::array managed{SIGUSR1, SIGTERM};
    const std::array bad{SIGSEGV};
    const std::array repeated{SIGTERM, SIGTERM};
    auto invalid = signal_service::create(*loop, bad);
    auto duplicate = signal_service::create(*loop, repeated);
    check(!invalid && invalid.error() == runtime_errc::invalid_argument &&
          !duplicate && duplicate.error() == runtime_errc::invalid_argument,
          "unsupported/duplicate managed signals");
    same_mask(baseline);

    auto service = signal_service::create(*loop, managed);
    check(service.has_value(), "create service");
    const auto blocked = current_mask();
    check(present(blocked, SIGTERM) && present(blocked, SIGUSR1) &&
          present(blocked, SIGUSR2) == present(baseline, SIGUSR2), "fixed managed mask");
    auto other = make_loop({.backend = kind});
    auto competing = signal_service::create(*other, managed);
    check(!competing && competing.error() == runtime_errc::invalid_state,
          "single coordinator");
    auto unmanaged = (*service)->subscribe(SIGUSR2, [](int) {});
    check(!unmanaged && unmanaged.error() == runtime_errc::invalid_argument,
          "only managed signals subscribe");

    const auto owner = std::this_thread::get_id();
    int seen = 0;
    registration second;
    registration added;
    auto first = (*service)->subscribe(SIGUSR1, [&](int signal) {
        check(signal == SIGUSR1 && std::this_thread::get_id() == owner, "owner delivery");
        ++seen;
        check(second.cancel().has_value(), "cancel another signal subscription");
        if (!added.active()) {
            auto next = (*service)->subscribe(SIGUSR1, [&](int) { seen += 10; });
            check(next.has_value(), "subscribe within callback");
            added = std::move(*next);
        }
    });
    auto cancelled = (*service)->subscribe(SIGUSR1, [](int) {
        check(false, "cancelled signal callback");
    });
    check(first && cancelled, "subscriptions");
    second = std::move(*cancelled);
    check(::kill(::getpid(), SIGUSR1) == 0 && loop->run_once().has_value() && seen == 1,
          "new subscription excluded from current signal record");
    check(::kill(::getpid(), SIGUSR1) == 0 && loop->run_once().has_value() && seen == 12,
          "deliver subsequent signal to both active subscriptions");

    auto stop = (*service)->subscribe(SIGTERM, [&](int signal) {
        check(signal == SIGTERM && std::this_thread::get_id() == owner, "shutdown delivery");
        check(loop->stop().has_value(), "stop from signal callback");
    });
    check(stop.has_value(), "subscribe shutdown");
    // Worker creation occurs after mask preparation. Process-directed signals
    // remain blocked in the worker and are consumed by the designated loop.
    std::thread worker([&] {
        const auto inherited = current_mask();
        check(present(inherited, SIGTERM) && present(inherited, SIGUSR1), "worker inherited mask");
        auto wrong = (*service)->close();
        check(!wrong && wrong.error() == runtime_errc::wrong_thread, "wrong-thread teardown rejected");
        check(::kill(::getpid(), SIGTERM) == 0, "send shutdown signal from worker");
    });
    check(loop->run().has_value() && loop->state() == loop_state::stopped, "signal stops loop");
    worker.join();
    check((*service)->close().has_value() && (*service)->close().has_value(), "idempotent teardown");
    check(!first->active() && !added.active() && !stop->active(), "subscriptions invalidated");
    same_mask(baseline);
    auto next_coordinator = signal_service::create(*other, managed);
    check(next_coordinator && (*next_coordinator)->close().has_value(), "coordinator released");
    same_mask(baseline);
}

auto partial_failure() -> void {
    auto loop = make_loop({.registration_capacity = 1, .backend = backend_kind::epoll});
    int fds[2]{};
    check(::pipe2(fds, O_NONBLOCK | O_CLOEXEC) == 0, "pipe");
    auto reader = unique_fd::adopt(fds[0]);
    auto writer = unique_fd::adopt(fds[1]);
    check(reader && writer, "adopt");
    auto watch = loop->watch(reader->borrow(), io_events::readable, [](io_events) {});
    check(watch.has_value(), "fill registration capacity");
    const auto baseline = current_mask();
    const std::array managed{SIGTERM};
    auto failed = signal_service::create(*loop, managed);
    check(!failed && failed.error() == runtime_errc::capacity_exhausted,
          "registration failure propagated");
    same_mask(baseline);
    check(loop->unwatch(*watch).has_value() && loop->run_once().has_value(), "release capacity");
    auto recovered = signal_service::create(*loop, managed);
    check(recovered && (*recovered)->close().has_value(), "failed creation released coordinator");
    same_mask(baseline);
}

class failing_backend final : public detail::wait_backend {
public:
    auto add(registration_id id, borrowed_fd, io_events) -> result<void> override {
        id_ = id;
        return {};
    }
    auto update(registration_id, io_events) -> result<void> override { return {}; }
    auto wait_into(detail::wait_deadline, detail::ready_batch& batch) -> result<void> override {
        batch = {{id_, io_events::error}};
        return {};
    }
    auto attach_wake(borrowed_fd) -> result<void> override { return {}; }
    auto retire(registration_id) -> result<void> override { return {}; }
    auto shutdown() noexcept -> void override {}
private:
    registration_id id_{};
};

auto typed_failure() -> void {
    const auto baseline = current_mask();
    auto loop = detail::event_loop_access::create({}, std::make_unique<failing_backend>());
    check(loop.has_value(), "fault injection loop");
    const std::array managed{SIGTERM};
    auto service = signal_service::create(**loop, managed);
    check(service.has_value(), "create on fake backend");
    auto outcome = (*loop)->run_once();
    check(!outcome && outcome.error() == std::errc::io_error &&
          (*loop)->state() == loop_state::stopped, "typed readiness failure preserved");
    check((*service)->close().has_value(), "cleanup after fail-stop");
    same_mask(baseline);
}

} // namespace

auto main() -> int {
    // This entire test executable runs in its own process. Arrange a known
    // preexisting mask (one unrelated signal blocked) and restore on exit.
    const auto original = current_mask();
    auto baseline = original;
    check(::sigdelset(&baseline, SIGTERM) == 0 && ::sigdelset(&baseline, SIGUSR1) == 0 &&
          ::sigaddset(&baseline, SIGUSR2) == 0 &&
          ::pthread_sigmask(SIG_SETMASK, &baseline, nullptr) == 0, "test baseline");
    conformance(backend_kind::poll);
    conformance(backend_kind::epoll);
    partial_failure();
    typed_failure();
    same_mask(baseline);
    check(::pthread_sigmask(SIG_SETMASK, &original, nullptr) == 0, "restore original test mask");
}
