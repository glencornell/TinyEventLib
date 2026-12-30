#include <tinyevent/event_loop.hpp>
#include <tinyevent/detail/linux/epoll_backend.hpp>
#include <tinyevent/detail/linux/poll_backend.hpp>
#include <tinyevent/detail/wait_backend.hpp>
#include <tinyevent/detail/submission_state.hpp>

#include <array>
#include <cerrno>
#include <cstdint>
#include <fcntl.h>
#include <unistd.h>
#include <cstdlib>
#include <iostream>
#include <latch>
#include <memory>
#include <thread>
#include <vector>

namespace {
using namespace tinyevent;

auto check(bool condition, const char* message) -> void {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

auto make_loop(loop_config config) -> std::unique_ptr<event_loop> {
    auto loop = event_loop::create(config);
    check(loop.has_value(), "create loop");
    return std::move(*loop);
}

// Signal a producer precisely when owner has chosen an indefinite kernel wait.
// This exercises wake-before-wait and wake-during-wait races without sleeps.
class gated_backend final : public detail::wait_backend {
public:
    gated_backend(std::unique_ptr<detail::wait_backend> backend, std::latch& gate)
        : backend_(std::move(backend)), gate_(gate) {}
    auto add(registration_id id, borrowed_fd fd, io_events interest) -> result<void> override {
        return backend_->add(id, fd, interest);
    }
    auto update(registration_id id, io_events interest) -> result<void> override {
        return backend_->update(id, interest);
    }
    auto retire(registration_id id) -> result<void> override { return backend_->retire(id); }
    auto attach_wake(borrowed_fd fd) -> result<void> override { return backend_->attach_wake(fd); }
    auto wait_into(detail::wait_deadline deadline, detail::ready_batch& batch)
        -> result<void> override {
        if (!deadline && !opened_) {
            opened_ = true;
            gate_.count_down();
        }
        return backend_->wait_into(deadline, batch);
    }
    auto shutdown() noexcept -> void override { backend_->shutdown(); }
private:
    std::unique_ptr<detail::wait_backend> backend_;
    std::latch& gate_;
    bool opened_{false};
};

auto gated_loop(backend_kind kind, std::latch& gate) -> std::unique_ptr<event_loop> {
    auto backend = kind == backend_kind::poll ? detail::make_poll_backend() :
                                                 detail::make_epoll_backend();
    check(backend.has_value(), "create kernel backend");
    auto loop = detail::event_loop_access::create(
        {.backend = kind}, std::make_unique<gated_backend>(std::move(*backend), gate));
    check(loop.has_value(), "attach private wake");
    return std::move(*loop);
}

auto wake_post_and_stop(backend_kind kind) -> void {
    {
        std::latch idle{1};
        auto loop = gated_loop(kind, idle);
        auto sender = loop->sender();
        const auto owner = std::this_thread::get_id();
        bool executed = false;
        std::thread producer([&] {
            idle.wait();
            check(sender.post([&] {
                check(std::this_thread::get_id() == owner, "owner-thread callback");
                executed = true;
                check(loop->stop().has_value(), "owner stop");
            }).has_value(), "wake blocked loop");
        });
        check(loop->run().has_value(), "run wakes");
        producer.join();
        check(executed && loop->state() == loop_state::stopped, "remote post delivered");
    }
    {
        std::latch idle{1};
        auto loop = gated_loop(kind, idle);
        auto sender = loop->sender();
        std::thread stopper([&] {
            idle.wait();
            check(sender.request_stop().has_value(), "wake blocked loop via stop");
            check(sender.request_stop().has_value(), "repeat stop");
            auto rejected = sender.post([] {});
            check(!rejected && (rejected.error() == runtime_errc::stopping ||
                               rejected.error() == runtime_errc::stopped), "admission closed");
        });
        check(loop->run().has_value() && loop->state() == loop_state::stopped, "remote stop");
        stopper.join();
        loop.reset();
        auto expired = sender.post([] {});
        check(!expired && expired.error() == runtime_errc::stopped &&
              sender.request_stop().has_value(), "sender safely outlives loop");
    }
}

auto concurrent_producers(backend_kind kind) -> void {
    constexpr int producer_count = 4;
    constexpr int per_producer = 200;
    auto loop = make_loop({.task_capacity = 8, .tasks_per_turn = 3, .backend = kind});
    const auto owner = std::this_thread::get_id();
    auto sender = loop->sender();
    std::vector<std::thread> producers;
    std::array<int, producer_count> next{};
    int executed = 0;
    for (int index = 0; index < producer_count; ++index) {
        producers.emplace_back([&, index, producer = sender] {
            for (int task_id = 0; task_id < per_producer; ++task_id) {
                while (true) {
                    auto submitted = producer.post([&, index, task_id] {
                        check(std::this_thread::get_id() == owner, "producer task owner");
                        const auto lane = static_cast<std::size_t>(index);
                        check(next[lane]++ == task_id, "FIFO per producer");
                        if (++executed == producer_count * per_producer) {
                            check(loop->stop().has_value(), "stop after all accepted work");
                        }
                    });
                    if (submitted) {
                        break;
                    }
                    check(submitted.error() == runtime_errc::capacity_exhausted,
                          "bounded producer backpressure");
                    std::this_thread::yield();
                }
            }
        });
    }
    check(loop->run().has_value(), "run producer stress");
    for (auto& producer : producers) {
        producer.join();
    }
    check(executed == producer_count * per_producer, "no lost/duplicated work");
}

struct destructor_probe {
    submission_handle sender;
    int& calls;
    ~destructor_probe() {
        ++calls;
        auto result = sender.post([] {});
        check(!result && (result.error() == runtime_errc::stopped ||
                          result.error() == runtime_errc::capacity_exhausted),
              "capture destructor may re-enter sender without deadlock");
    }
};

auto shutdown_policy(backend_kind kind) -> void {
    auto loop = make_loop({.task_capacity = 1, .backend = kind});
    auto sender = loop->sender();
    int captures_destroyed = 0;
    int calls = 0;
    auto queued = std::make_unique<destructor_probe>(sender, captures_destroyed);
    check(sender.post([&, value = std::move(queued)] {
        (void)value;
        ++calls;
    }).has_value(), "accepted task");
    auto rejected_probe = std::make_unique<destructor_probe>(sender, captures_destroyed);
    auto full = sender.post([value = std::move(rejected_probe)] { (void)value; });
    check(!full && full.error() == runtime_errc::capacity_exhausted &&
          captures_destroyed == 1, "rejected capture destroyed outside mutex");
    check(sender.request_stop().has_value(), "stop before run");
    check(loop->run().has_value() && calls == 0 && captures_destroyed == 2,
          "stop discards accepted unclaimed task outside mutex");
    auto stopped = sender.post([] {});
    check(!stopped && stopped.error() == runtime_errc::stopped, "closed sender");
}

auto stop_during_callback(backend_kind kind) -> void {
    auto loop = make_loop({.backend = kind});
    auto sender = loop->sender();
    std::latch entered{1};
    std::latch stop_returned{1};
    int calls = 0;
    check(sender.post([&] {
        entered.count_down();
        stop_returned.wait();
        ++calls; // Already-claimed work may finish.
    }).has_value(), "first task");
    check(sender.post([&] { calls += 100; }).has_value(), "queued task");
    std::thread worker([&] {
        entered.wait();
        check(sender.request_stop().has_value(), "request concurrent stop");
        stop_returned.count_down();
    });
    check(loop->run().has_value() && calls == 1, "no claim after observed stop");
    worker.join();
}

auto wake_coalescing() -> void {
    auto created = detail::submission_state::create(3);
    check(created.has_value(), "create wake state");
    auto& state = **created;
    const int fd = state.wake_descriptor().native_handle();
    check((::fcntl(fd, F_GETFD) & FD_CLOEXEC) != 0 &&
          (::fcntl(fd, F_GETFL) & O_NONBLOCK) != 0, "wake flags");
    for (int i = 0; i < 3; ++i) {
        check(state.post([] {}).has_value(), "burst submission");
    }
    std::uint64_t counter{};
    check(::read(fd, &counter, sizeof(counter)) == static_cast<ssize_t>(sizeof(counter)) &&
          counter == 1, "one wake for nonempty queue burst");
    check(::read(fd, &counter, sizeof(counter)) == -1 && errno == EAGAIN,
          "counter drained");
    for (int i = 0; i < 3; ++i) {
        check(static_cast<bool>(state.claim()), "claim queued work");
    }
    check(state.post([] {}).has_value() &&
          ::read(fd, &counter, sizeof(counter)) == static_cast<ssize_t>(sizeof(counter)) &&
          counter == 1, "empty-to-nonempty wakes again");
    state.close();
}

auto concurrent_teardown(backend_kind kind) -> void {
    auto loop = make_loop({.task_capacity = 8, .backend = kind});
    auto sender = loop->sender();
    std::latch first_post{1};
    std::thread producer([&] {
        check(sender.post([] {}).has_value(), "first accepted post");
        first_post.count_down();
        while (true) {
            auto result = sender.post([] {});
            if (!result) {
                if (result.error() == runtime_errc::stopped ||
                    result.error() == runtime_errc::stopping) {
                    break;
                }
                check(result.error() == runtime_errc::capacity_exhausted, "teardown backpressure");
                std::this_thread::yield();
            }
        }
    });
    first_post.wait();
    loop.reset(); // Producer retains only its submission state, no loop pointer.
    producer.join();
    check(sender.request_stop().has_value(), "idempotent stop after destruction");
}

} // namespace

auto main() -> int {
    wake_coalescing();
    for (auto backend : {backend_kind::poll, backend_kind::epoll}) {
        for (int i = 0; i < 20; ++i) {
            wake_post_and_stop(backend);
        }
        concurrent_producers(backend);
        shutdown_policy(backend);
        stop_during_callback(backend);
        concurrent_teardown(backend);
    }
}
