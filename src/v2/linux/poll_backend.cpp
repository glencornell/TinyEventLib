#include <tinyevent/detail/linux/poll_backend.hpp>

#include <cerrno>
#include <fcntl.h>
#include <map>
#include <new>

namespace tinyevent::detail {
namespace {

[[nodiscard]] short native_interest(io_events interest) noexcept {
    short bits = 0;
    if (any(interest & io_events::readable)) {
        bits |= POLLIN;
    }
    if (any(interest & io_events::writable)) {
        bits |= POLLOUT;
    }
    if (any(interest & io_events::priority)) {
        bits |= POLLPRI;
    }
    return bits;
}

[[nodiscard]] io_events typed_events(short bits) noexcept {
    auto events = io_events::none;
    if ((bits & POLLIN) != 0) { events |= io_events::readable; }
    if ((bits & POLLOUT) != 0) { events |= io_events::writable; }
    if ((bits & POLLPRI) != 0) { events |= io_events::priority; }
    if ((bits & POLLERR) != 0) { events |= io_events::error; }
    if ((bits & POLLHUP) != 0) { events |= io_events::hangup; }
    if ((bits & POLLNVAL) != 0) { events |= io_events::invalid; }
    return events;
}

class poll_backend final : public wait_backend {
public:
    explicit poll_backend(poll_function call) noexcept : poll_call_(call) {}

    result<void> add(registration_id id, borrowed_fd fd, io_events interest) override {
        if (stopped_) {
            return std::unexpected(make_error_code(runtime_errc::stopped));
        }
        if (!id || !fd || !valid_interest(interest) || watches_.contains(id)) {
            return std::unexpected(make_error_code(runtime_errc::invalid_argument));
        }
        // Check validity without taking ownership or changing descriptor flags.
        int flags;
        do {
            flags = ::fcntl(fd.native_handle(), F_GETFD);
        } while (flags == -1 && errno == EINTR);
        if (flags == -1) {
            return std::unexpected(system_error_from_errno(errno));
        }
        try {
            watches_.emplace(id, pollfd{fd.native_handle(), native_interest(interest), 0});
            return {};
        } catch (const std::bad_alloc&) {
            return std::unexpected(make_error_code(runtime_errc::allocation_failed));
        }
    }

    result<void> update(registration_id id, io_events interest) override {
        if (stopped_) {
            return std::unexpected(make_error_code(runtime_errc::stopped));
        }
        if (!valid_interest(interest)) {
            return std::unexpected(make_error_code(runtime_errc::invalid_argument));
        }
        const auto found = watches_.find(id);
        if (found == watches_.end()) {
            return std::unexpected(make_error_code(runtime_errc::invalid_registration));
        }
        found->second.events = native_interest(interest);
        return {};
    }

    result<void> prepare(std::size_t capacity) override {
        // One extra slot for the private wake descriptor.
        if (capacity >= descriptors_.max_size() || capacity >= identities_.max_size()) {
            return std::unexpected(make_error_code(runtime_errc::capacity_exhausted));
        }
        try {
            descriptors_.reserve(capacity + 1);
            identities_.reserve(capacity + 1);
            prepared_ = true;
            return {};
        } catch (const std::bad_alloc&) {
            return std::unexpected(make_error_code(runtime_errc::allocation_failed));
        }
    }

    result<void> wait_into(wait_deadline deadline, ready_batch& batch) override {
        if (stopped_) {
            return std::unexpected(make_error_code(runtime_errc::stopped));
        }
        try {
            // One pollfd per subscription. Linux poll supports duplicated
            // fd numbers and applies each entry's own interest independently.
            descriptors_.clear();
            identities_.clear();
            batch.clear();
            const auto sources = watches_.size() + (wake_ ? 1U : 0U);
            if (prepared_ && (sources > descriptors_.capacity() || sources > identities_.capacity() ||
                              watches_.size() > batch.capacity())) {
                return std::unexpected(make_error_code(runtime_errc::capacity_exhausted));
            }
            descriptors_.reserve(sources);
            identities_.reserve(sources);
            if (wake_) {
                descriptors_.push_back(pollfd{wake_.native_handle(), POLLIN, 0});
                identities_.push_back({}); // Reserved internal wake identity.
            }
            batch.reserve(watches_.size());
            for (const auto& [id, entry] : watches_) {
                descriptors_.push_back(entry);
                identities_.push_back(id);
            }

            while (true) {
                const auto timeout = wait_timeout_ms(deadline);
                const auto count = poll_call_(descriptors_.data(),
                    static_cast<nfds_t>(descriptors_.size()), timeout);
                if (count < 0) {
                    const auto error = errno;
                    if (error != EINTR) {
                        return std::unexpected(system_error_from_errno(error));
                    }
                    // Interrupted waits are not errors. Recompute the remaining
                    // timeout, and yield an expired deadline to the dispatcher.
                    if (deadline && *deadline <= std::chrono::steady_clock::now()) {
                        return {};
                    }
                    continue;
                }
                if (count == 0) {
                    // A distant deadline may require more than INT_MAX ms.
                    if (deadline && *deadline > std::chrono::steady_clock::now()) {
                        continue;
                    }
                    return {};
                }
                for (std::size_t i = 0; i < descriptors_.size(); ++i) {
                    const auto events = typed_events(descriptors_[i].revents);
                    if (!identities_[i]) {
                        if (any(events & (io_events::error | io_events::hangup | io_events::invalid))) {
                            return std::unexpected(std::make_error_code(std::errc::io_error));
                        }
                    } else if (any(events)) {
                        batch.push_back({identities_[i], events});
                    }
                }
                return {};
            }
        } catch (const std::bad_alloc&) {
            return std::unexpected(make_error_code(runtime_errc::allocation_failed));
        }
    }

    result<void> attach_wake(borrowed_fd fd) override {
        if (stopped_ || wake_ || !fd) {
            return std::unexpected(make_error_code(runtime_errc::invalid_argument));
        }
        wake_ = fd;
        return {};
    }

    result<void> retire(registration_id id) override {
        watches_.erase(id);
        return {};
    }

    void shutdown() noexcept override {
        stopped_ = true;
        watches_.clear();
        wake_ = {};
    }

private:
    const poll_function poll_call_;
    bool stopped_{false};
    bool prepared_{false};
    borrowed_fd wake_;
    std::map<registration_id, pollfd> watches_;
    std::vector<pollfd> descriptors_;
    std::vector<registration_id> identities_;
};

} // namespace

result<std::unique_ptr<wait_backend>> make_poll_backend(poll_function poll_call) {
    if (!poll_call) {
        return std::unexpected(make_error_code(runtime_errc::invalid_argument));
    }
    try {
        return std::make_unique<poll_backend>(poll_call);
    } catch (const std::bad_alloc&) {
        return std::unexpected(make_error_code(runtime_errc::allocation_failed));
    }
}

} // namespace tinyevent::detail
