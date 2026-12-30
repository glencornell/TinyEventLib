#pragma once

#include <tinyevent/event_loop.hpp>
#include <tinyevent/registration.hpp>

#include <chrono>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

namespace tinyevent::detail {

using wait_deadline = std::optional<std::chrono::steady_clock::time_point>;

// The backend reports identities and event bits, never calls application code.
// No deadline means wait indefinitely; an elapsed deadline means don't block.
// The backend owns only its own resources, never the watched descriptors.
struct ready_notification {
    registration_id id;
    io_events events;
};

using ready_batch = std::vector<ready_notification>;
using ready_callback = std::move_only_function<result<void>(io_events)>;

[[nodiscard]] constexpr auto valid_interest(io_events events) noexcept -> bool {
    constexpr auto allowed = io_events::readable | io_events::writable | io_events::priority;
    return (events & allowed) == events;
}

// Convert an absolute steady-clock deadline to Linux millisecond wait
// semantics without overflowing on distant deadlines or truncating early.
[[nodiscard]] inline auto wait_timeout_ms(wait_deadline deadline,
    std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now()) noexcept -> int {
    using namespace std::chrono;
    if (!deadline) {
        return -1;
    }
    if (*deadline <= now) {
        return 0;
    }
    constexpr auto limit = milliseconds{std::numeric_limits<int>::max()};
    if (now <= steady_clock::time_point::max() - limit && *deadline > now + limit) {
        return std::numeric_limits<int>::max();
    }
    return static_cast<int>(ceil<milliseconds>(*deadline - now).count());
}

class wait_backend {
public:
    virtual ~wait_backend() = default;
    [[nodiscard]] virtual auto add(
        registration_id id, borrowed_fd fd, io_events interest) -> result<void> = 0;
    [[nodiscard]] virtual auto update(registration_id id, io_events interest) -> result<void> = 0;
    // Reuse caller-owned storage. The previous batch is exhausted before
    // this call; implementations clear it and append the next snapshot.
    [[nodiscard]] virtual auto wait_into(wait_deadline deadline, ready_batch& batch)
        -> result<void> = 0;
    // Only the internal conformance tests need a standalone returned batch.
    [[nodiscard]] auto wait(wait_deadline deadline) -> result<ready_batch> {
        ready_batch batch;
        auto waited = wait_into(deadline, batch);
        if (!waited) {
            return std::unexpected(waited.error());
        }
        return batch;
    }
    // Strict profile must reserve all scratch capacity before dispatch.
    [[nodiscard]] virtual auto prepare(std::size_t) -> result<void> {
        return std::unexpected(make_error_code(runtime_errc::unsupported_operation));
    }
    // A private wake fd, not a user registration or callback. Wait returns
    // even if only this descriptor is readable; the owner drains it.
    [[nodiscard]] virtual auto attach_wake(borrowed_fd fd) -> result<void> = 0;
    // Retire cancelled registrations before reclaiming their callback storage.
    [[nodiscard]] virtual auto retire(registration_id id) -> result<void> = 0;
    // Terminal, idempotent cleanup of all backend registrations. Must not
    // execute callbacks; normal operation errors are reported by wait/retire.
    virtual auto shutdown() noexcept -> void = 0;
};

// Internal injection seam, not a public backend-extension API.
struct event_loop_access {
    [[nodiscard]] static auto create(
        loop_config config, std::unique_ptr<wait_backend> backend,
        clock_source clock = []() noexcept { return timer_clock::now(); })
        -> result<std::unique_ptr<event_loop>> {
        return event_loop::create_with_backend(config, std::move(backend), std::move(clock));
    }
    [[nodiscard]] static auto running(event_loop& loop) -> bool;
    [[nodiscard]] static auto registration_admission(event_loop& loop) -> result<void>;
    [[nodiscard]] static auto bounded(event_loop& loop) -> bool;
    [[nodiscard]] static auto register_ready(
        event_loop& loop, io_callback callback) -> result<registration>;
    [[nodiscard]] static auto watch_internal(
        event_loop& loop, borrowed_fd fd, io_events interest, ready_callback callback)
        -> result<registration>;
};

} // namespace tinyevent::detail
