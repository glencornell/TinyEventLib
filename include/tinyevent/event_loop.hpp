#pragma once

#include <tinyevent/detail/timer_clock.hpp>
#include <tinyevent/io_events.hpp>
#include <tinyevent/linux/unique_fd.hpp>
#include <tinyevent/registration.hpp>
#include <tinyevent/result.hpp>
#include <tinyevent/task.hpp>
#include <tinyevent/submission_handle.hpp>

#include <cstddef>
#include <chrono>
#include <memory>
#include <optional>
#include <utility>

namespace tinyevent {

enum class backend_kind { poll, epoll };

enum class loop_state { ready, running, stopping, stopped };

// Bounded seals callback registration on the first dispatch and reserves
// runtime-owned wait/queue storage before dispatch begins.
enum class runtime_profile { general, bounded };

struct loop_config {
    std::size_t task_capacity{1024};
    std::size_t tasks_per_turn{64};
    std::size_t registration_capacity{1024}; // Per source category.
    std::size_t readiness_per_turn{64};
    std::size_t timers_per_turn{64};
    backend_kind backend{backend_kind::poll};
    runtime_profile profile{runtime_profile::general};
};

namespace detail {
class wait_backend;
struct event_loop_access;
}

// Construct and operate on one owner thread. Stop is terminal; create a new
// loop to restart. Use sender() for cross-thread submission/stop.
// Destroy a live loop on its owner; after terminal stop a synchronized
// ownership handoff for destruction is permitted.
class event_loop final {
public:
    using clock_type = std::chrono::steady_clock;
    [[nodiscard]] static auto create(
        loop_config config = {}) -> result<std::unique_ptr<event_loop>>;
    ~event_loop() noexcept;

    event_loop(const event_loop&) = delete;
    auto operator=(const event_loop&) -> event_loop& = delete;
    event_loop(event_loop&&) = delete;
    auto operator=(event_loop&&) -> event_loop& = delete;

    [[nodiscard]] auto state() const noexcept -> result<loop_state>;
    [[nodiscard]] auto post(task work) -> result<void>;
    // Copy this producer capability before handing work to another thread.
    [[nodiscard]] auto sender() const noexcept -> submission_handle;
    // Borrowed descriptor; retain the returned registration and cancel it
    // via unwatch before closing or replacing the descriptor on the owner thread.
    [[nodiscard]] auto watch(
        borrowed_fd fd, io_events interest, io_callback callback) -> result<registration>;
    // Synchronously remove the kernel interest and cancel the subscription.
    // Call before closing/replacing a borrowed descriptor (all its watches).
    [[nodiscard]] auto unwatch(registration& handle) -> result<void>;
    // Retains identity; discards pending reports for this watch on success.
    [[nodiscard]] auto update_watch(
        const registration& handle, io_events interest) -> result<void>;
    // A deadline in the past is eligible in the next timer dispatch phase.
    [[nodiscard]] auto schedule_at(clock_type::time_point deadline, task callback)
        -> result<registration>;

    template<typename Duration>
    [[nodiscard]] auto schedule_at(
        std::chrono::time_point<clock_type, Duration> deadline, task callback)
        -> result<registration> {
        auto converted = detail::checked_timer_duration(deadline.time_since_epoch());
        if (!converted) {
            return std::unexpected(converted.error());
        }
        return schedule_at(clock_type::time_point{*converted}, std::move(callback));
    }

    // Nonpositive one-shot delays are immediately eligible. Positive
    // sub-tick delays round up; invalid/out-of-range conversions fail.
    template<typename Rep, typename Period>
    [[nodiscard]] auto schedule_after(
        std::chrono::duration<Rep, Period> delay, task callback) -> result<registration> {
        auto converted = detail::checked_timer_duration(delay);
        if (!converted) {
            return std::unexpected(converted.error());
        }
        return schedule_relative(*converted, false, std::move(callback));
    }

    // Phase-preserving periodic schedule, first expiry one interval from now.
    template<typename Rep, typename Period>
    [[nodiscard]] auto schedule_every(
        std::chrono::duration<Rep, Period> interval, task callback) -> result<registration> {
        auto converted = detail::checked_timer_duration(interval);
        if (!converted) {
            return std::unexpected(converted.error());
        }
        return schedule_relative(*converted, true, std::move(callback));
    }

    [[nodiscard]] auto run() -> result<void>;
    [[nodiscard]] auto run_once() -> result<void>;
    [[nodiscard]] auto stop() -> result<void>;

private:
    friend struct detail::event_loop_access;
    struct impl;
    explicit event_loop(std::unique_ptr<impl> data) noexcept;
    [[nodiscard]] static auto create_with_backend(
        loop_config config, std::unique_ptr<detail::wait_backend> backend,
        detail::clock_source clock) -> result<std::unique_ptr<event_loop>>;
    [[nodiscard]] auto schedule_relative(
        clock_type::duration delay, bool periodic, task callback) -> result<registration>;
    [[nodiscard]] auto schedule_timer(
        clock_type::time_point deadline, std::optional<clock_type::duration> period,
        task callback) -> result<registration>;
    [[nodiscard]] auto execute(bool single_turn) -> result<void>;

    std::unique_ptr<impl> data_;
};

} // namespace tinyevent
