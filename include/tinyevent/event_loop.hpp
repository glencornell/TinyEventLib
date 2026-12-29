#pragma once

#include <tinyevent/io_events.hpp>
#include <tinyevent/linux/unique_fd.hpp>
#include <tinyevent/registration.hpp>
#include <tinyevent/result.hpp>
#include <tinyevent/task.hpp>

#include <cstddef>
#include <memory>

namespace tinyevent {

enum class loop_state { ready, running, stopping, stopped };

struct loop_config {
    std::size_t task_capacity{1024};
    std::size_t tasks_per_turn{64};
    std::size_t registration_capacity{1024}; // Per source category.
    std::size_t readiness_per_turn{64};
    std::size_t timers_per_turn{64};
};

namespace detail {
class wait_backend;
struct event_loop_access;
}

// Construct and operate on one owner thread. Stop is terminal; create a new
// loop to restart. Cross-thread submission/stop is a separate capability.
class event_loop final {
public:
    [[nodiscard]] static result<std::unique_ptr<event_loop>> create(
        loop_config config = {});
    ~event_loop() noexcept;

    event_loop(const event_loop&) = delete;
    event_loop& operator=(const event_loop&) = delete;
    event_loop(event_loop&&) = delete;
    event_loop& operator=(event_loop&&) = delete;

    [[nodiscard]] result<loop_state> state() const noexcept;
    [[nodiscard]] result<void> post(task work);
    // Borrowed descriptor; retain the returned registration and cancel it
    // before closing or replacing the descriptor on the owner thread.
    [[nodiscard]] result<registration> watch(
        borrowed_fd fd, io_events interest, io_callback callback);
    // Retains identity; discards pending reports for this watch on success.
    [[nodiscard]] result<void> update_watch(
        const registration& handle, io_events interest);
    [[nodiscard]] result<void> run();
    [[nodiscard]] result<void> run_once();
    [[nodiscard]] result<void> stop();

private:
    friend struct detail::event_loop_access;
    struct impl;
    explicit event_loop(std::unique_ptr<impl> data) noexcept;
    [[nodiscard]] static result<std::unique_ptr<event_loop>> create_with_backend(
        loop_config config, std::unique_ptr<detail::wait_backend> backend);
    [[nodiscard]] result<void> execute(bool single_turn);

    std::unique_ptr<impl> data_;
};

} // namespace tinyevent
