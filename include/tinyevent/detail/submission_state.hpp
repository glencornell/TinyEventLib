#pragma once

#include <tinyevent/linux/unique_fd.hpp>
#include <tinyevent/submission_handle.hpp>

#include <cstddef>
#include <list>
#include <mutex>
#include <utility>

namespace tinyevent::detail {

class submission_state final {
public:
    [[nodiscard]] static auto create(std::size_t capacity)
        -> result<std::shared_ptr<submission_state>>;

    [[nodiscard]] auto wake_descriptor() const noexcept -> borrowed_fd { return wake_.borrow(); }
    [[nodiscard]] auto post(task work) -> result<void>;
    [[nodiscard]] auto request_stop() -> result<void>;
    [[nodiscard]] auto stop_requested() const -> bool;
    [[nodiscard]] auto pending() const -> std::size_t;
    [[nodiscard]] auto claim() -> task;
    [[nodiscard]] auto drain_wake() -> result<void>;

    auto begin_stop() -> void;
    auto close() noexcept -> void;

    submission_state(unique_fd wake, std::size_t capacity)
        : wake_(std::move(wake)), free_(capacity) {}

private:
    // Called only with mutex held; EAGAIN means a wake is already pending.
    [[nodiscard]] auto notify_locked() noexcept -> result<void>;

    // Return an exclusively leased node after releasing callable storage.
    auto recycle(std::list<task>& slot) -> void;

    mutable std::mutex mutex_;
    unique_fd wake_;
    std::list<task> queue_;
    std::list<task> free_; // Preallocated empty nodes; never grow at runtime.
    bool stopping_{false};
    bool closed_{false};
};

} // namespace tinyevent::detail
