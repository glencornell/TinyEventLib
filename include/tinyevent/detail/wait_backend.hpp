#pragma once

#include <tinyevent/event_loop.hpp>
#include <tinyevent/registration.hpp>

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <utility>
#include <vector>

namespace tinyevent::detail {

using wait_deadline = std::optional<std::chrono::steady_clock::time_point>;

// The backend reports identities and event bits, never calls application code.
// No deadline means wait indefinitely; an elapsed deadline means don't block.
// Future Linux backends will supply the typed I/O flags and descriptor watches.
struct ready_notification {
    registration_id id;
    std::uint32_t events;
};

using ready_batch = std::vector<ready_notification>;
using ready_callback = std::move_only_function<void(std::uint32_t)>;

class wait_backend {
public:
    virtual ~wait_backend() = default;
    [[nodiscard]] virtual result<ready_batch> wait(wait_deadline deadline) = 0;
    [[nodiscard]] virtual result<void> wake() = 0;
    // Retire cancelled registrations before reclaiming their callback storage.
    [[nodiscard]] virtual result<void> retire(registration_id id) = 0;
    // Terminal, idempotent cleanup of all backend registrations. Must not
    // execute callbacks; normal operation errors are reported by wait/retire.
    virtual void shutdown() noexcept = 0;
};

// Internal injection seam, not a public backend-extension API.
struct event_loop_access {
    [[nodiscard]] static result<std::unique_ptr<event_loop>> create(
        loop_config config, std::unique_ptr<wait_backend> backend) {
        return event_loop::create_with_backend(config, std::move(backend));
    }
    [[nodiscard]] static result<registration> register_ready(
        event_loop& loop, ready_callback callback);
    [[nodiscard]] static result<registration> schedule_at(
        event_loop& loop, std::chrono::steady_clock::time_point deadline, task callback);
};

} // namespace tinyevent::detail
