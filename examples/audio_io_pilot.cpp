// Synthetic device and control-plane integration. No audio hardware or network
// dependency; the packet payload is deterministic test data, not recorded audio.
#include <tinyevent/event_loop.hpp>
#include <tinyevent/event_loop_thread.hpp>
#include <tinyevent/linux/signal_service.hpp>
#include <tinyevent/tv.hpp>

#ifdef TINYEVENT_COUNT_ALLOCATIONS
#include "allocation_probe.hpp"
#endif

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <fcntl.h>
#include <iostream>
#include <memory>
#include <poll.h>
#include <pthread.h>
#include <span>
#include <stdexcept>
#include <string_view>
#include <sys/socket.h>
#include <system_error>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {
#ifdef TINYEVENT_COUNT_ALLOCATIONS
namespace probe = tv::test;
#else
namespace probe {
inline constexpr bool allocation_probe_enabled = false;
[[nodiscard]] auto allocation_count() noexcept -> std::size_t { return 0; }
} // namespace probe
#endif
using namespace std::chrono_literals;
using clock_type = tv::event_loop::clock_type;

// 240 stereo S16 frames at 48 kHz = exactly 5 ms per simulated device period.
constexpr auto period = 5ms;
constexpr std::size_t samples = 240 * 2;
using pcm_block = std::array<std::int16_t, samples>;

auto check(bool condition, const char* what) -> void {
    if (!condition) {
        throw std::runtime_error(what);
    }
}

template<class T>
auto checked(tv::result<T> result, const char* what) -> T {
    if (!result) {
        throw std::system_error(result.error(), what);
    }
    return std::move(*result);
}

auto checked(tv::result<void> result, const char* what) -> void {
    if (!result) {
        throw std::system_error(result.error(), what);
    }
}

auto syscall_ok(int result, const char* what) -> void {
    if (result < 0) {
        throw std::system_error(tv::system_error_from_errno(errno), what);
    }
}

auto adopt_pair(const int (&fds)[2]) -> std::array<tv::unique_fd, 2> {
    auto first = tv::unique_fd::adopt(fds[0]);
    if (!first) {
        (void)::close(fds[0]);
        (void)::close(fds[1]);
        throw std::system_error(first.error(), "adopt first descriptor");
    }
    auto second = tv::unique_fd::adopt(fds[1]);
    if (!second) {
        (void)::close(fds[1]);
        throw std::system_error(second.error(), "adopt second descriptor");
    }
    return {std::move(*first), std::move(*second)};
}

auto device_pair() -> std::array<tv::unique_fd, 2> {
    int fds[2]{};
    syscall_ok(::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, fds),
               "socketpair");
    return adopt_pair(fds);
}

auto pipe_pair() -> std::array<tv::unique_fd, 2> {
    int fds[2]{};
    syscall_ok(::pipe2(fds, O_NONBLOCK | O_CLOEXEC), "pipe2");
    return adopt_pair(fds);
}

// An application adapter, not a library abstraction. Keep native pollfd order,
// masks and revents for device-specific interpretation. The runtime watches
// are wake hints; never interpret a partial callback batch as an entire set.
auto interest_for(short events) -> tv::io_events {
    constexpr auto supported = POLLIN | POLLOUT | POLLPRI;
    check((events & ~supported) == 0, "unsupported native poll interest");
    auto interest = tv::io_events::none;
    if ((events & POLLIN) != 0) { interest |= tv::io_events::readable; }
    if ((events & POLLOUT) != 0) { interest |= tv::io_events::writable; }
    if ((events & POLLPRI) != 0) { interest |= tv::io_events::priority; }
    return interest;
}

auto refresh(std::span<pollfd> fds) -> bool {
    for (auto& fd : fds) { fd.revents = 0; }
    const int ready = ::poll(fds.data(), static_cast<nfds_t>(fds.size()), 0);
    if (ready < 0 && errno == EINTR) { return false; } // retry on next wake
    syscall_ok(ready, "refresh native descriptor set");
    return ready != 0;
}

// One runtime notification (budget = 1) must suffice to obtain a fresh
// complete native set, including duplicate fd entries and terminal reports.
// This is NOT a promise of atomic snapshots across different kernel waits.
auto verify_aggregate(tv::backend_kind backend) -> void {
    auto device = device_pair();
    auto hup = pipe_pair();
    auto err = pipe_pair();
    const char byte = 'x';
    check(::send(device[1].native_handle(), &byte, 1, MSG_NOSIGNAL) == 1, "prime input");
    checked(hup[1].reset(), "close HUP peer");
    checked(err[0].reset(), "close ERR peer");
    std::array<pollfd, 4> native{{
        {device[0].native_handle(), POLLIN, 0},
        {device[0].native_handle(), POLLOUT, 0},
        {hup[0].native_handle(), 0, 0},
        {err[1].native_handle(), 0, 0}
    }};
    auto loop = checked(tv::event_loop::create({
        .task_capacity = 4, .registration_capacity = 4, .readiness_per_turn = 1,
        .backend = backend, .profile = tv::runtime_profile::bounded}), "aggregate loop");
    std::array<tv::registration, 4> watches;
    unsigned callbacks = 0;
    for (std::size_t i = 0; i < native.size(); ++i) {
        watches[i] = checked(loop->watch(tv::borrowed_fd{native[i].fd},
            interest_for(native[i].events), [&](tv::io_events) {
                ++callbacks;
                check(refresh(native), "native set ready");
                check((native[0].revents & POLLIN) != 0 &&
                      (native[1].revents & POLLOUT) != 0 &&
                      (native[2].revents & POLLHUP) != 0 &&
                      (native[3].revents & POLLERR) != 0, "native aggregate reports");
                char received{};
                check(::recv(device[0].native_handle(), &received, 1, 0) == 1 &&
                      received == byte, "drain input");
                check(refresh(native) && (native[0].revents & POLLIN) == 0 &&
                      (native[1].revents & POLLOUT) != 0, "refresh clears stale revents");
                checked(loop->stop(), "stop aggregate loop");
            }), "watch aggregate entry");
    }
    checked(loop->run_once(), "aggregate dispatch");
    check(callbacks == 1, "one callback; complete native set");
    for (const auto& watch : watches) { check(!watch.active(), "retired aggregate watch"); }
    // All fd owners outlive the explicitly stopped loop.
}

auto send_block(int fd, const pcm_block& block) -> bool {
    const auto count = ::send(fd, block.data(), sizeof(block), MSG_NOSIGNAL);
    if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
        return false;
    }
    if (count < 0) { throw std::system_error(tv::system_error_from_errno(errno), "send block"); }
    check(static_cast<std::size_t>(count) == sizeof(block), "short synthetic packet send");
    return true;
}

auto receive_block(int fd, pcm_block& block) -> bool {
    const auto count = ::recv(fd, block.data(), sizeof(block), MSG_TRUNC);
    if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
        return false;
    }
    if (count < 0) { throw std::system_error(tv::system_error_from_errno(errno), "receive block"); }
    check(static_cast<std::size_t>(count) == sizeof(block), "short/truncated synthetic packet");
    return true;
}

// Force actual nonblocking backpressure independent of the host's timing.
// Writable notifications must resume after space is freed, then disappear
// when interest is disabled. Setup/drain loops have an explicit finite cap.
auto verify_backpressure(tv::backend_kind backend) -> void {
    auto device = device_pair();
    const int buffer_bytes = 4096;
    syscall_ok(::setsockopt(device[0].native_handle(), SOL_SOCKET, SO_SNDBUF,
                            &buffer_bytes, sizeof(buffer_bytes)), "small send buffer");
    pcm_block packet{};
    std::size_t queued = 0;
    while (queued < 128 && send_block(device[0].native_handle(), packet)) { ++queued; }
    check(queued > 0 && queued < 128, "forced full device buffer");
    auto loop = checked(tv::event_loop::create({
        .task_capacity = 2, .registration_capacity = 2, .readiness_per_turn = 1,
        .backend = backend, .profile = tv::runtime_profile::bounded}), "backpressure loop");
    unsigned callbacks = 0;
    tv::registration watch;
    watch = checked(loop->watch(device[0].borrow(), tv::io_events::writable,
        [&](tv::io_events events) {
            check(tv::any(events & tv::io_events::writable), "write readiness resumes");
            check(send_block(device[0].native_handle(), packet), "one bounded write");
            ++callbacks;
            checked(loop->update_watch(watch, tv::io_events::none), "disable writable interest");
        }), "watch backpressured device");
    checked(loop->run_once(), "full buffer dispatch");
    check(callbacks == 0, "no writable spin on full buffer");
    for (std::size_t i = 0; i < queued; ++i) {
        check(receive_block(device[1].native_handle(), packet), "drain fixture");
    }
    checked(loop->run_once(), "writable dispatch");
    check(callbacks == 1, "one write after drain");
    checked(loop->run_once(), "disabled writable dispatch");
    check(callbacks == 1, "no writable spin after disabling interest");
    checked(loop->unwatch(watch), "synchronous detach before close");
    checked(device[0].reset(), "close detached writer");
    checked(loop->stop(), "stop backpressure loop");
}

auto sample(std::size_t sequence, std::size_t index) noexcept -> std::int16_t {
    return static_cast<std::int16_t>((sequence + index) % 30000U);
}

auto mask_now() -> sigset_t {
    sigset_t mask{};
    const int error = ::pthread_sigmask(SIG_SETMASK, nullptr, &mask);
    if (error != 0) { throw std::system_error(tv::system_error_from_errno(error), "read signal mask"); }
    return mask;
}

auto equal_mask(const sigset_t& a, const sigset_t& b) -> bool {
    for (int signo = 1; signo < NSIG; ++signo) {
        if (::sigismember(&a, signo) != ::sigismember(&b, signo)) { return false; }
    }
    return true;
}

auto report(std::string_view label, std::vector<clock_type::duration>& values, std::size_t count)
    -> void {
    if (count == 0) { return; }
    const auto end = values.begin() + static_cast<std::ptrdiff_t>(count);
    std::sort(values.begin(), end);
    const auto us = [](auto duration) { return std::chrono::duration<double, std::micro>(duration).count(); };
    const auto p99 = (count * 99 + 99) / 100 - 1;
    std::cout << label << "_us p50=" << us(values[(count - 1) / 2])
              << " p99=" << us(values[p99]) << " max=" << us(values[count - 1]) << '\n';
}

auto run_pilot(tv::backend_kind backend, std::size_t target, bool with_worker) -> void {
    verify_aggregate(backend);
    verify_backpressure(backend);

    // Own both synthetic device pairs outside the dispatcher. The runtime
    // only borrows them. All application storage is prepared before dispatch.
    auto capture = device_pair();
    auto playback = device_pair();
    std::array<pollfd, 2> native{{
        {capture[0].native_handle(), POLLIN, 0},
        {playback[0].native_handle(), 0, 0}
    }};
    const auto capture_flags = ::fcntl(native[0].fd, F_GETFL);
    const auto playback_flags = ::fcntl(native[1].fd, F_GETFL);
    syscall_ok(capture_flags, "capture flags");
    syscall_ok(playback_flags, "playback flags");

    std::vector<clock_type::duration> lateness(target), transit(target);
    std::vector<clock_type::duration> control_latency(with_worker ? target : 0);
    std::vector<tv::task> worker_tasks;
    pcm_block input{}, output{}, received{};
    clock_type::time_point injection{}, nominal{};
    std::size_t produced = 0, processed = 0, sent = 0, completed = 0, acknowledged = 0;
    std::size_t backpressure = 0, estimated_coalesced = 0, timer_calls = 0, pump_calls = 0;
    bool pending_output = false, completion_requested = false, timed_out = false;
    int stop_signal = 0;

    const tv::loop_config config{.task_capacity = 4, .tasks_per_turn = 1,
        .registration_capacity = 8, .readiness_per_turn = 1, .timers_per_turn = 1,
        .backend = backend, .profile = tv::runtime_profile::bounded};
    auto loop = checked(tv::event_loop::create(config), "create bounded loop");
    const auto previous_mask = mask_now();
    const std::array managed{SIGINT, SIGTERM};
    auto signals = checked(tv::signal_service::create(*loop, managed), "create signal service");
    auto stop = [&](int signo) {
        stop_signal = signo;
        checked(loop->stop(), "signal stop");
    };
    auto sigint = checked(signals->subscribe(SIGINT, stop), "subscribe SIGINT");
    auto sigterm = checked(signals->subscribe(SIGTERM, stop), "subscribe SIGTERM");

    auto maybe_finish = [&] {
        if (completed == target && (!with_worker || acknowledged == target) && !completion_requested) {
            completion_requested = true;
            // Deliver one ordinary, blocked signal on the coordinating owner.
            // Its signalfd callback, not an async handler, performs shutdown.
            check(std::raise(SIGTERM) == 0, "raise shutdown signal");
        }
    };

    // One in-flight block. A callback performs at most one native poll,
    // one receive and one send attempt, with no unbounded drain loop.
    tv::registration capture_watch, playback_watch;
    auto set_interest = [&](std::size_t index, tv::registration& watch, short flags) {
        checked(loop->update_watch(watch, interest_for(flags)), "change device interest");
        native[index].events = flags;
    };
    auto pump = [&](tv::io_events) {
        ++pump_calls;
        if (!refresh(native)) { return; }
        for (const auto& fd : native) {
            check((fd.revents & (POLLERR | POLLHUP | POLLNVAL)) == 0, "device terminal report");
        }
        if (pending_output && (native[1].revents & POLLOUT) != 0 &&
            send_block(native[1].fd, output)) {
            pending_output = false;
            ++sent;
            set_interest(1, playback_watch, 0); // avoid an always-writable spin
            set_interest(0, capture_watch, POLLIN);
        }
        if (!pending_output && (native[0].revents & POLLIN) != 0 &&
            receive_block(native[0].fd, input)) {
            check(processed < produced, "unexpected capture block");
            for (std::size_t i = 0; i < samples; ++i) {
                check(input[i] == sample(processed, i), "capture payload/order");
                output[i] = static_cast<std::int16_t>(input[i] / 2);
            }
            ++processed;
            pending_output = true;
            set_interest(0, capture_watch, 0);
            set_interest(1, playback_watch, POLLOUT);
        }
    };
    capture_watch = checked(loop->watch(capture[0].borrow(), interest_for(native[0].events), pump),
                            "watch capture");
    playback_watch = checked(loop->watch(playback[0].borrow(), interest_for(native[1].events), pump),
                             "watch playback");
    auto sink_watch = checked(loop->watch(playback[1].borrow(), tv::io_events::readable,
        [&](tv::io_events events) {
            check(!tv::any(events & (tv::io_events::error | tv::io_events::hangup |
                                      tv::io_events::invalid)), "sink terminal report");
            if (receive_block(playback[1].native_handle(), received)) {
                check(completed < sent && completed < target, "unexpected playback block");
                for (std::size_t i = 0; i < samples; ++i) {
                    check(received[i] == static_cast<std::int16_t>(sample(completed, i) / 2),
                          "processed payload/order");
                }
                transit[completed++] = clock_type::now() - injection;
                maybe_finish();
            }
        }), "watch sink");

    // Optional control-plane loop. Preconstruct round-trip tasks; neither
    // loop exposes its event_loop reference to the other thread.
    std::unique_ptr<tv::event_loop_thread> worker;
    tv::submission_handle worker_sender;
    if (with_worker) {
        worker_tasks.reserve(target);
        const auto owner_sender = loop->sender();
        for (std::size_t i = 0; i < target; ++i) {
            tv::task ack = [&] {
                check(acknowledged < produced, "unexpected worker acknowledgment");
                control_latency[acknowledged++] = clock_type::now() - injection;
                maybe_finish();
            };
            worker_tasks.emplace_back([owner_sender, ack = std::move(ack)]() mutable {
                auto result = owner_sender.post(std::move(ack));
                // An external shutdown can close owner admission mid-round-trip.
                if (!result && result.error() != tv::runtime_errc::stopped &&
                    result.error() != tv::runtime_errc::stopping) {
                    checked(std::move(result), "worker acknowledgment");
                }
            });
        }
        // Create after the coordinating signal service; mask inheritance is
        // required before the worker starts dispatching.
        worker = checked(tv::event_loop_thread::start(config, [](tv::event_loop&) -> tv::result<void> {
            const auto mask = mask_now();
            if (::sigismember(&mask, SIGINT) != 1 || ::sigismember(&mask, SIGTERM) != 1) {
                return std::unexpected(tv::make_error_code(tv::runtime_errc::invalid_state));
            }
            return {};
        }), "start control worker");
        worker_sender = worker->sender();
    }

    // A watchdog is a liveness guard, not a performance threshold.
    auto watchdog = checked(loop->schedule_after(period * static_cast<long>(target) * 10 + 5s,
        [&] { timed_out = true; checked(loop->stop(), "watchdog stop"); }), "watchdog");

    const auto origin = clock_type::now();
    nominal = origin + period;
    auto timer = checked(loop->schedule_every(period, [&] {
        const auto now = clock_type::now();
        ++timer_calls;
        if (!completion_requested) {
            if (produced != completed || (with_worker && acknowledged != produced)) {
                ++backpressure; // never queue a catch-up burst
            } else if (produced < target) {
                for (std::size_t i = 0; i < samples; ++i) { input[i] = sample(produced, i); }
                injection = clock_type::now();
                if (send_block(capture[1].native_handle(), input)) {
                    lateness[produced] = std::max(clock_type::duration::zero(), now - nominal);
                    const auto index = produced++;
                    if (with_worker) {
                        checked(worker_sender.post(std::move(worker_tasks[index])), "post control task");
                    }
                } else {
                    ++backpressure;
                }
            }
        }
        // Approximate the runtime's phase-preserving advance using the
        // registration time bracket and the callback's completion time.
        const auto end = clock_type::now();
        const auto extra = end > nominal ? (end - nominal) / period : 0;
        estimated_coalesced += static_cast<std::size_t>(extra);
        nominal += period * (extra + 1);
    }), "periodic audio clock");
    const auto registration_window = clock_type::now() - origin;

    const auto allocation_start = probe::allocation_count();
    const auto began = clock_type::now();
    const auto status = loop->run();
    const auto elapsed = clock_type::now() - began;
    const auto allocations = probe::allocation_count() - allocation_start;

    // Explicit teardown, including error outcomes: quiesce the worker
    // before restoring the signal mask; stop releases all device watches.
    if (worker) {
        checked(worker->request_stop(), "request worker stop");
        checked(worker->join(), "join worker");
    }
    checked(signals->close(), "close signal service");
    check(equal_mask(previous_mask, mask_now()), "original signal mask restored");
    check(!capture_watch.active() && !playback_watch.active() && !sink_watch.active() &&
          !timer.active() && !watchdog.active() && !sigint.active() && !sigterm.active(),
          "all registrations retired");
    check(::fcntl(native[0].fd, F_GETFL) == capture_flags &&
          ::fcntl(native[1].fd, F_GETFL) == playback_flags, "borrows and flags preserved");
    for (auto& fd : capture) { checked(fd.reset(), "close capture descriptor"); }
    for (auto& fd : playback) { checked(fd.reset(), "close playback descriptor"); }
    checked(status, "run pilot");
    check(!timed_out && (stop_signal == SIGINT || stop_signal == SIGTERM), "signal shutdown, not watchdog");
    check(completion_requested && produced == target && processed == target && sent == target &&
          completed == target && (!with_worker || acknowledged == target), "all blocks/acks completed");
    if (probe::allocation_probe_enabled) {
        check(allocations == 0, "no C++ new requests during normal dispatch");
    }

    std::cout << "backend=" << (backend == tv::backend_kind::poll ? "poll" : "epoll")
              << " worker=" << (with_worker ? "yes" : "no") << " blocks=" << completed
              << " acks=" << acknowledged << " timer_calls=" << timer_calls << " pump_calls=" << pump_calls
              << " backpressure=" << backpressure << " estimated_coalesced=" << estimated_coalesced
              << " elapsed_ms=" << std::chrono::duration<double, std::milli>(elapsed).count()
              << " phase_window_us=" << std::chrono::duration<double, std::micro>(registration_window).count()
              << " cpp_new=";
    if (probe::allocation_probe_enabled) { std::cout << allocations; }
    else { std::cout << "not-instrumented"; }
    std::cout << '\n';
    report("timer_lateness", lateness, completed);
    report("injection_to_sink", transit, completed);
    if (with_worker) { report("injection_to_ack", control_latency, acknowledged); }
}
} // namespace

auto main(int argc, char** argv) -> int {
    try {
        const auto backend = argc > 1 ? std::string_view{argv[1]} : "poll";
        check(backend == "poll" || backend == "epoll", "backend must be poll or epoll");
        std::size_t blocks = 200;
        if (argc > 2) {
            const std::string_view count{argv[2]};
            const auto [end, error] = std::from_chars(count.data(), count.data() + count.size(), blocks);
            check(error == std::errc{} && end == count.data() + count.size() &&
                  blocks >= 1 && blocks <= 10000, "block count must be 1..10000");
        }
        check(argc <= 4 && (argc < 4 || std::string_view{argv[3]} == "worker"),
              "usage: tinyevent_audio_io_pilot [poll|epoll] [blocks] [worker]");
        run_pilot(backend == "poll" ? tv::backend_kind::poll : tv::backend_kind::epoll,
                  blocks, argc == 4);
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << "audio I/O pilot: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
