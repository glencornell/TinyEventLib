#include <tinyevent/event_loop.hpp>
#include <tinyevent/event_loop_thread.hpp>
#include "allocation_probe.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <fcntl.h>
#include <iostream>
#include <semaphore>
#include <string_view>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {
using namespace tinyevent;
using namespace std::chrono_literals;
using clock_type = event_loop::clock_type;
using time_point = clock_type::time_point;
using samples = std::vector<std::int64_t>;

auto check(bool condition, const char* message) -> void {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

template<typename T>
auto take(result<T> value) -> T {
    if (!value) {
        std::cerr << value.error() << '\n';
        std::exit(EXIT_FAILURE);
    }
    return std::move(*value);
}

auto require(result<void> outcome) -> void {
    if (!outcome) {
        std::cerr << outcome.error() << '\n';
        std::exit(EXIT_FAILURE);
    }
}

auto ns(clock_type::duration elapsed) -> std::int64_t {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count();
}

auto report(std::string_view workload, samples values, std::size_t allocations) -> void {
    std::sort(values.begin(), values.end());
    const auto percentile = [&](std::size_t percent) {
        return values[(values.size() - 1) * percent / 100];
    };
    std::cout << workload << ',' << values.size() << ',' << percentile(50) << ','
              << percentile(95) << ',' << percentile(99) << ',' << values.back() << ','
              << allocations << '\n';
}

auto descriptor_dispatch(loop_config cfg) -> void {
    constexpr std::size_t watches = 64;
    constexpr std::size_t iterations = 10000;
    auto loop = take(event_loop::create(cfg));
    std::vector<unique_fd> readers, writers;
    std::vector<registration> registrations;
    samples latency(iterations);
    time_point start{};
    std::size_t sample = 0;
    for (std::size_t i = 0; i < watches; ++i) {
        int fds[2]{};
        check(::pipe2(fds, O_NONBLOCK | O_CLOEXEC) == 0, "pipe");
        readers.push_back(take(unique_fd::adopt(fds[0])));
        writers.push_back(take(unique_fd::adopt(fds[1])));
        registrations.push_back(take(loop->watch(readers.back().borrow(), io_events::readable,
            [&, fd = fds[0]](io_events events) {
                char byte{};
                check(any(events & io_events::readable) && ::read(fd, &byte, 1) == 1,
                      "read ready pipe");
                latency[sample++] = ns(clock_type::now() - start);
            })));
    }
    auto before = test::allocation_count();
    for (std::size_t i = 0; i < iterations; ++i) {
        start = clock_type::now();
        check(::write(writers[i % watches].borrow().native_handle(), "x", 1) == 1, "write pipe");
        require(loop->run_once());
    }
    auto allocations = test::allocation_count() - before;
    check(sample == iterations, "all readiness callbacks");
    require(loop->stop());
    report("descriptor_dispatch", std::move(latency), allocations);
}

auto timer_jitter(loop_config cfg) -> void {
    constexpr std::size_t count = 200;
    constexpr auto interval = 2ms;
    auto loop = take(event_loop::create(cfg));
    samples jitter(count);
    std::vector<registration> registrations;
    registrations.reserve(count);
    const auto origin = clock_type::now() + 20ms;
    for (std::size_t i = 0; i < count; ++i) {
        const auto deadline = origin + interval * static_cast<long>(i);
        registrations.push_back(take(loop->schedule_at(deadline, [&, i, deadline] {
            jitter[i] = ns(clock_type::now() - deadline);
            if (i == count - 1) { require(loop->stop()); }
        })));
    }
    const auto before = test::allocation_count();
    require(loop->run());
    report("timer_jitter", std::move(jitter), test::allocation_count() - before);
}

auto task_throughput(loop_config cfg) -> void {
    constexpr std::size_t batch = 64;
    constexpr std::size_t turns = 3000;
    auto loop = take(event_loop::create(cfg));
    std::size_t executed = 0;
    const auto before = test::allocation_count();
    const auto start = clock_type::now();
    for (std::size_t turn = 0; turn < turns; ++turn) {
        for (std::size_t i = 0; i < batch; ++i) {
            require(loop->post([&executed] { ++executed; }));
        }
        require(loop->run_once());
    }
    const auto elapsed = clock_type::now() - start;
    const auto allocations = test::allocation_count() - before;
    check(executed == batch * turns, "all posted tasks");
    require(loop->stop());
    std::cout << "task_throughput," << executed << ",tasks/s,"
              << static_cast<double>(executed) / std::chrono::duration<double>(elapsed).count()
              << ",allocation_requests," << allocations << '\n';
}

auto producer_wake(loop_config cfg, bool prebuilt) -> void {
    constexpr std::size_t iterations = 1000;
    samples latency(iterations);
    std::binary_semaphore finished{0};
    auto worker = take(event_loop_thread::start(cfg));
    const auto sender = worker->sender();
    time_point start{};
    std::size_t index = 0;
    const auto callback = [&] {
        latency[index++] = ns(clock_type::now() - start);
        finished.release();
    };
    std::vector<task> prepared;
    if (prebuilt) {
        prepared.reserve(iterations);
        for (std::size_t i = 0; i < iterations; ++i) {
            prepared.emplace_back(callback);
        }
    }
    const auto before = test::allocation_count();
    for (std::size_t i = 0; i < iterations; ++i) {
        // Give the owner a chance to go idle; no claim of exact kernel entry.
        std::this_thread::sleep_for(100us);
        start = clock_type::now();
        if (prebuilt) {
            require(sender.post(std::move(prepared[i])));
        } else {
            require(sender.post(callback));
        }
        finished.acquire();
    }
    require(worker->request_stop());
    require(worker->join());
    report(prebuilt ? "producer_wake_prebuilt" : "producer_wake", std::move(latency),
           test::allocation_count() - before);
}
auto suite(loop_config cfg, std::string_view profile) -> void {
    std::cout << "\nbackend," << (cfg.backend == backend_kind::poll ? "poll" : "epoll")
              << ",profile," << profile
              << "\nworkload,samples,p50_ns,p95_ns,p99_ns,max_ns,allocation_requests\n";
    descriptor_dispatch(cfg);
    timer_jitter(cfg);
    task_throughput(cfg);
    producer_wake(cfg, false);
    producer_wake(cfg, true);
}
} // namespace

auto main() -> int {
    static_assert(tinyevent::test::allocation_probe_enabled);
    for (const auto backend : {backend_kind::poll, backend_kind::epoll}) {
#ifdef TINYEVENT_BASELINE
        // Reproduce the pre-profile measurement against the parent commit.
        suite({.backend = backend}, "original-baseline");
#else
        suite({.backend = backend}, "general");
        suite({.backend = backend, .profile = runtime_profile::bounded}, "bounded");
#endif
    }
}
