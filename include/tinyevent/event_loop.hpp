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
    [[nodiscard]] static result<std::unique_ptr<event_loop>> create(
        loop_config config = {});
    ~event_loop() noexcept;

    event_loop(const event_loop&) = delete;
    event_loop& operator=(const event_loop&) = delete;
    event_loop(event_loop&&) = delete;
    event_loop& operator=(event_loop&&) = delete;

    [[nodiscard]] result<loop_state> state() const noexcept;
    [[nodiscard]] result<void> post(task work);
    // Copy this producer capability before handing work to another thread.
    [[nodiscard]] submission_handle sender() const noexcept;
    // Borrowed descriptor; retain the returned registration and cancel it
    // via unwatch before closing or replacing the descriptor on the owner thread.
    [[nodiscard]] result<registration> watch(
        borrowed_fd fd, io_events interest, io_callback callback);
    // Synchronously remove the kernel interest and cancel the subscription.
    // Call before closing/replacing a borrowed descriptor (all its watches).
    [[nodiscard]] result<void> unwatch(registration& handle);
    // Retains identity; discards pending reports for this watch on success.
    [[nodiscard]] result<void> update_watch(
        const registration& handle, io_events interest);
    // A deadline in the past is eligible in the next timer dispatch phase.
    [[nodiscard]] result<registration> schedule_at(clock_type::time_point deadline, task callback);

    template<typename Duration>
    [[nodiscard]] result<registration> schedule_at(
        std::chrono::time_point<clock_type, Duration> deadline, task callback) {
        auto converted = detail::checked_timer_duration(deadline.time_since_epoch());
        if (!converted) {
            return std::unexpected(converted.error());
        }
        return schedule_at(clock_type::time_point{*converted}, std::move(callback));
    }

    // Nonpositive one-shot delays are immediately eligible. Positive
    // sub-tick delays round up; invalid/out-of-range conversions fail.
    template<typename Rep, typename Period>
    [[nodiscard]] result<registration> schedule_after(
        std::chrono::duration<Rep, Period> delay, task callback) {
        auto converted = detail::checked_timer_duration(delay);
        if (!converted) {
            return std::unexpected(converted.error());
        }
        return schedule_relative(*converted, false, std::move(callback));
    }

    // Phase-preserving periodic schedule, first expiry one interval from now.
    template<typename Rep, typename Period>
    [[nodiscard]] result<registration> schedule_every(
        std::chrono::duration<Rep, Period> interval, task callback) {
        auto converted = detail::checked_timer_duration(interval);
        if (!converted) {
            return std::unexpected(converted.error());
        }
        return schedule_relative(*converted, true, std::move(callback));
    }

    [[nodiscard]] result<void> run();
    [[nodiscard]] result<void> run_once();
    [[nodiscard]] result<void> stop();

private:
    friend struct detail::event_loop_access;
    struct impl;
    explicit event_loop(std::unique_ptr<impl> data) noexcept;
    [[nodiscard]] static result<std::unique_ptr<event_loop>> create_with_backend(
        loop_config config, std::unique_ptr<detail::wait_backend> backend,
        detail::clock_source clock);
    [[nodiscard]] result<registration> schedule_relative(
        clock_type::duration delay, bool periodic, task callback);
    [[nodiscard]] result<registration> schedule_timer(
        clock_type::time_point deadline, std::optional<clock_type::duration> period,
        task callback);
    [[nodiscard]] result<void> execute(bool single_turn);

    std::unique_ptr<impl> data_;
};

} // namespace tinyevent
