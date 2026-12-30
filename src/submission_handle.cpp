#include <tinyevent/detail/submission_state.hpp>

#include <cerrno>
#include <cstdint>
#include <new>
#include <iterator>
#include <sys/eventfd.h>
#include <unistd.h>
#include <utility>

namespace tinyevent {
namespace detail {

auto submission_state::create(std::size_t capacity) -> result<std::shared_ptr<submission_state>> {
    if (capacity == 0) {
        return std::unexpected(make_error_code(runtime_errc::invalid_argument));
    }
    if (capacity > std::list<task>{}.max_size()) {
        return std::unexpected(make_error_code(runtime_errc::capacity_exhausted));
    }
    const int raw = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (raw == -1) {
        return std::unexpected(system_error_from_errno(errno));
    }
    auto fd = unique_fd::adopt(raw);
    if (!fd) {
        (void)::close(raw);
        return std::unexpected(fd.error());
    }
    try {
        return std::make_shared<submission_state>(std::move(*fd), capacity);
    } catch (const std::bad_alloc&) {
        return std::unexpected(make_error_code(runtime_errc::allocation_failed));
    }
}

auto submission_state::notify_locked() noexcept -> result<void> {
    const std::uint64_t increment = 1;
    ssize_t bytes;
    do {
        bytes = ::write(wake_.native_handle(), &increment, sizeof(increment));
    } while (bytes == -1 && errno == EINTR);
    if (bytes == -1) {
        const auto error = errno;
        if (error == EAGAIN || error == EWOULDBLOCK) {
            return {}; // Counter already nonzero/saturated; wait is readable.
        }
        return std::unexpected(system_error_from_errno(error));
    }
    if (bytes != static_cast<ssize_t>(sizeof(increment))) {
        return std::unexpected(std::make_error_code(std::errc::io_error));
    }
    return {};
}

auto submission_state::recycle(std::list<task>& slot) -> void {
    // User-defined move/destruction can re-enter the sender. Do not execute
    // either while holding mutex_. A node is leased until recycled.
    slot.front() = nullptr;
    const std::lock_guard lock{mutex_};
    if (!closed_) {
        free_.splice(free_.end(), slot);
    }
}

auto submission_state::post(task work) -> result<void> {
    std::list<task> slot;
    {
        const std::lock_guard lock{mutex_};
        if (closed_) {
            return std::unexpected(make_error_code(runtime_errc::stopped));
        }
        if (stopping_) {
            return std::unexpected(make_error_code(runtime_errc::stopping));
        }
        if (!work) {
            return std::unexpected(make_error_code(runtime_errc::invalid_argument));
        }
        if (free_.empty()) {
            return std::unexpected(make_error_code(runtime_errc::capacity_exhausted));
        }
        slot.splice(slot.end(), free_, free_.begin());
    }

    // Move into a private, preallocated node without executing user code
    // under the lock. Only publication defines FIFO order and acceptance.
    slot.front() = std::move(work);
    result<void> outcome;
    {
        const std::lock_guard lock{mutex_};
        if (closed_) {
            outcome = std::unexpected(make_error_code(runtime_errc::stopped));
        } else if (stopping_) {
            outcome = std::unexpected(make_error_code(runtime_errc::stopping));
        } else {
            const bool was_empty = queue_.empty();
            queue_.splice(queue_.end(), slot);
            if (was_empty) {
                outcome = notify_locked();
                if (!outcome) {
                    slot.splice(slot.end(), queue_, std::prev(queue_.end()));
                }
            }
        }
    }
    if (!slot.empty()) {
        recycle(slot);
    }
    return outcome;
}

auto submission_state::request_stop() -> result<void> {
    const std::lock_guard lock{mutex_};
    if (closed_) {
        return {};
    }
    stopping_ = true;
    return notify_locked();
}

auto submission_state::stop_requested() const -> bool {
    const std::lock_guard lock{mutex_};
    return stopping_;
}

auto submission_state::pending() const -> std::size_t {
    const std::lock_guard lock{mutex_};
    return queue_.size();
}

auto submission_state::claim() -> task {
    std::list<task> slot;
    {
        const std::lock_guard lock{mutex_};
        if (stopping_ || queue_.empty()) {
            return {};
        }
        slot.splice(slot.end(), queue_, queue_.begin());
    }
    auto work = std::move(slot.front());
    recycle(slot);
    return work;
}

auto submission_state::drain_wake() -> result<void> {
    const std::lock_guard lock{mutex_};
    std::uint64_t counter{};
    ssize_t bytes;
    do {
        bytes = ::read(wake_.native_handle(), &counter, sizeof(counter));
    } while (bytes == -1 && errno == EINTR);
    if (bytes == -1) {
        const auto error = errno;
        if (error == EAGAIN || error == EWOULDBLOCK) {
            return {};
        }
        return std::unexpected(system_error_from_errno(error));
    }
    if (bytes != static_cast<ssize_t>(sizeof(counter))) {
        return std::unexpected(std::make_error_code(std::errc::io_error));
    }
    return {};
}

auto submission_state::begin_stop() -> void {
    const std::lock_guard lock{mutex_};
    stopping_ = true;
}

auto submission_state::close() noexcept -> void {
    // Splice without allocating and destroy captures outside synchronization.
    std::list<task> discarded;
    {
        const std::lock_guard lock{mutex_};
        stopping_ = true;
        closed_ = true;
        discarded.splice(discarded.end(), queue_);
        discarded.splice(discarded.end(), free_);
        (void)wake_.reset();
    }
}

} // namespace detail

auto submission_handle::post(task work) const -> result<void> {
    if (auto state = state_.lock()) {
        try {
            return state->post(std::move(work));
        } catch (const std::system_error& error) {
            return std::unexpected(error.code());
        }
    }
    return std::unexpected(make_error_code(runtime_errc::stopped));
}

auto submission_handle::request_stop() const -> result<void> {
    if (auto state = state_.lock()) {
        try {
            return state->request_stop();
        } catch (const std::system_error& error) {
            return std::unexpected(error.code());
        }
    }
    return {}; // Terminal stop is idempotent, even after loop destruction.
}

} // namespace tinyevent
