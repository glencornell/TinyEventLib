#include <tinyevent/detail/submission_state.hpp>

#include <cerrno>
#include <cstdint>
#include <new>
#include <sys/eventfd.h>
#include <unistd.h>
#include <utility>

namespace tinyevent {
namespace detail {

result<std::shared_ptr<submission_state>> submission_state::create(std::size_t capacity) {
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

result<void> submission_state::post(task work) {
    // Any rejected callback storage is destroyed after releasing the mutex.
    task rejected;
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
    if (queue_.size() >= capacity_) {
        return std::unexpected(make_error_code(runtime_errc::capacity_exhausted));
    }
    const bool was_empty = queue_.empty();
    try {
        queue_.push_back(std::move(work));
    } catch (const std::bad_alloc&) {
        return std::unexpected(make_error_code(runtime_errc::allocation_failed));
    }
    if (was_empty) {
        auto wake = notify_locked();
        if (!wake) {
            rejected = std::move(queue_.back());
            queue_.pop_back();
            return wake;
        }
    }
    return {};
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
    const std::lock_guard lock{mutex_};
    if (stopping_ || queue_.empty()) {
        return {};
    }
    auto work = std::move(queue_.front());
    queue_.pop_front();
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
