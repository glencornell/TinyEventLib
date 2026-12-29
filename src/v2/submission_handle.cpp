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

result<std::shared_ptr<submission_state>> submission_state::create(std::size_t capacity) {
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

result<void> submission_state::notify_locked() noexcept {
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

void submission_state::recycle(std::list<task>& slot) {
    // User-defined move/destruction can re-enter the sender. Do not execute
    // either while holding mutex_. A node is leased until recycled.
    slot.front() = nullptr;
    const std::lock_guard lock{mutex_};
    if (!closed_) {
        free_.splice(free_.end(), slot);
    }
}

result<void> submission_state::post(task work) {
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

result<void> submission_state::request_stop() {
    const std::lock_guard lock{mutex_};
    if (closed_) {
        return {};
    }
    stopping_ = true;
    return notify_locked();
}

bool submission_state::stop_requested() const {
    const std::lock_guard lock{mutex_};
    return stopping_;
}

std::size_t submission_state::pending() const {
    const std::lock_guard lock{mutex_};
    return queue_.size();
}

task submission_state::claim() {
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

result<void> submission_state::drain_wake() {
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

void submission_state::begin_stop() {
    const std::lock_guard lock{mutex_};
    stopping_ = true;
}

void submission_state::close() noexcept {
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

result<void> submission_handle::post(task work) const {
    if (auto state = state_.lock()) {
        try {
            return state->post(std::move(work));
        } catch (const std::system_error& error) {
            return std::unexpected(error.code());
        }
    }
    return std::unexpected(make_error_code(runtime_errc::stopped));
}

result<void> submission_handle::request_stop() const {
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
