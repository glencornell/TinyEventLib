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
    [[nodiscard]] static result<std::shared_ptr<submission_state>> create(std::size_t capacity);

    [[nodiscard]] borrowed_fd wake_descriptor() const noexcept { return wake_.borrow(); }
    [[nodiscard]] result<void> post(task work);
    [[nodiscard]] result<void> request_stop();
    [[nodiscard]] bool stop_requested() const;
    [[nodiscard]] std::size_t pending() const;
    [[nodiscard]] task claim();
    [[nodiscard]] result<void> drain_wake();

    void begin_stop();
    void close() noexcept;

    submission_state(unique_fd wake, std::size_t capacity)
        : wake_(std::move(wake)), free_(capacity) {}

private:
    // Called only with mutex held; EAGAIN means a wake is already pending.
    [[nodiscard]] result<void> notify_locked() noexcept;

    // Return an exclusively leased node after releasing callable storage.
    void recycle(std::list<task>& slot);

    mutable std::mutex mutex_;
    unique_fd wake_;
    std::list<task> queue_;
    std::list<task> free_; // Preallocated empty nodes; never grow at runtime.
    bool stopping_{false};
    bool closed_{false};
};

} // namespace tinyevent::detail
