#pragma once

#include <atomic>
#include <thread>

namespace tinyevent::detail {

enum class registration_status { active, executing, cancelled };

// The registry owns this state. Handles borrow it using weak_ptr, so a handle
// may outlive registry shutdown. Only the logical cancellation flag can be
// set outside the owner thread by destruction of a handle.
struct registration_state {
    explicit registration_state(std::thread::id owner_thread) noexcept
        : owner(owner_thread) {}

    const std::thread::id owner;
    std::atomic<registration_status> status{registration_status::active};

    [[nodiscard]] bool live() const noexcept {
        return status.load(std::memory_order_acquire) != registration_status::cancelled;
    }

    void cancel() noexcept {
        status.store(registration_status::cancelled, std::memory_order_release);
    }

    [[nodiscard]] bool claim() noexcept {
        auto expected = registration_status::active;
        return status.compare_exchange_strong(expected, registration_status::executing,
                                              std::memory_order_acq_rel);
    }

    void finish() noexcept {
        auto expected = registration_status::executing;
        // Do not revive a registration cancelled during dispatch.
        (void)status.compare_exchange_strong(expected, registration_status::active,
                                             std::memory_order_acq_rel);
    }
};

} // namespace tinyevent::detail
