#include <tinyevent/detail/linux/epoll_backend.hpp>

#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <limits>
#include <map>
#include <new>
#include <unistd.h>

namespace tinyevent::detail {
namespace {

[[nodiscard]] auto native_interest(io_events events) noexcept -> std::uint32_t {
    std::uint32_t bits = 0;
    if (any(events & io_events::readable)) { bits |= EPOLLIN; }
    if (any(events & io_events::writable)) { bits |= EPOLLOUT; }
    if (any(events & io_events::priority)) { bits |= EPOLLPRI; }
    return bits;
}

[[nodiscard]] auto typed_events(std::uint32_t bits) noexcept -> io_events {
    auto result = io_events::none;
    if ((bits & EPOLLIN) != 0) { result |= io_events::readable; }
    if ((bits & EPOLLOUT) != 0) { result |= io_events::writable; }
    if ((bits & EPOLLPRI) != 0) { result |= io_events::priority; }
    if ((bits & EPOLLERR) != 0) { result |= io_events::error; }
    if ((bits & EPOLLHUP) != 0) { result |= io_events::hangup; }
    return result;
}

struct descriptor_group {
    int fd;
    std::map<registration_id, io_events> subscriptions;

    [[nodiscard]] auto mask() const noexcept -> io_events {
        auto aggregate = io_events::none;
        for (const auto& [id, interest] : subscriptions) {
            (void)id;
            aggregate |= interest;
        }
        return aggregate;
    }
};

class epoll_backend final : public wait_backend {
    using group_map = std::map<std::uint64_t, descriptor_group>;
public:
    epoll_backend(unique_fd fd, epoll_wait_function wait_call) noexcept
        : epoll_(std::move(fd)), wait_call_(wait_call) {}

    auto add(registration_id id, borrowed_fd fd, io_events interest) -> result<void> override {
        if (!epoll_) {
            return std::unexpected(make_error_code(runtime_errc::stopped));
        }
        if (!id || !fd || !valid_interest(interest) || find_id(id) != groups_.end()) {
            return std::unexpected(make_error_code(runtime_errc::invalid_argument));
        }
        int flags;
        do {
            flags = ::fcntl(fd.native_handle(), F_GETFD);
        } while (flags == -1 && errno == EINTR);
        if (flags == -1) {
            return std::unexpected(system_error_from_errno(errno));
        }
        try {
            auto group = std::find_if(groups_.begin(), groups_.end(), [&](const auto& entry) {
                return entry.second.fd == fd.native_handle();
            });
            if (group != groups_.end()) {
                // Allocate before modifying the kernel. Roll back the new
                // subscription if EPOLL_CTL_MOD fails.
                group->second.subscriptions.emplace(id, interest);
                auto changed = configure(EPOLL_CTL_MOD, group->first, group->second);
                if (!changed) {
                    group->second.subscriptions.erase(id);
                    return changed;
                }
                return {};
            }
            if (next_token_ == 0) {
                return std::unexpected(make_error_code(runtime_errc::capacity_exhausted));
            }
            descriptor_group fresh{fd.native_handle(), {}};
            fresh.subscriptions.emplace(id, interest);
            auto inserted = groups_.try_emplace(next_token_, std::move(fresh)).first;
            auto installed = configure(EPOLL_CTL_ADD, inserted->first, inserted->second);
            if (!installed) {
                groups_.erase(inserted);
                return installed;
            }
            ++next_token_;
            return {};
        } catch (const std::bad_alloc&) {
            return std::unexpected(make_error_code(runtime_errc::allocation_failed));
        }
    }

    auto update(registration_id id, io_events interest) -> result<void> override {
        if (!epoll_) {
            return std::unexpected(make_error_code(runtime_errc::stopped));
        }
        if (!valid_interest(interest)) {
            return std::unexpected(make_error_code(runtime_errc::invalid_argument));
        }
        const auto group = find_id(id);
        if (group == groups_.end()) {
            return std::unexpected(make_error_code(runtime_errc::invalid_registration));
        }
        auto& old = group->second.subscriptions.find(id)->second;
        const auto previous = std::exchange(old, interest);
        auto changed = configure(EPOLL_CTL_MOD, group->first, group->second);
        if (!changed) {
            old = previous;
        }
        return changed;
    }

    auto prepare(std::size_t capacity) -> result<void> override {
        if (capacity >= native_.max_size() ||
            capacity >= static_cast<std::size_t>(std::numeric_limits<int>::max())) {
            return std::unexpected(make_error_code(runtime_errc::capacity_exhausted));
        }
        try {
            native_.reserve(capacity + 1);
            prepared_ = true;
            return {};
        } catch (const std::bad_alloc&) {
            return std::unexpected(make_error_code(runtime_errc::allocation_failed));
        }
    }

    auto wait_into(wait_deadline deadline, ready_batch& ready) -> result<void> override {
        if (!epoll_) {
            return std::unexpected(make_error_code(runtime_errc::stopped));
        }
        try {
            const auto sources = groups_.size() + (wake_ ? 1U : 0U);
            if (sources > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
                return std::unexpected(make_error_code(runtime_errc::capacity_exhausted));
            }
            const auto native_size = std::max<std::size_t>(1, sources);
            if (prepared_ && native_size > native_.capacity()) {
                return std::unexpected(make_error_code(runtime_errc::capacity_exhausted));
            }
            native_.resize(native_size);
            ready.clear();
            while (true) {
                const int count = wait_call_(epoll_.native_handle(), native_.data(),
                    static_cast<int>(native_.size()), wait_timeout_ms(deadline));
                if (count < 0) {
                    const auto error = errno;
                    if (error != EINTR) {
                        return std::unexpected(system_error_from_errno(error));
                    }
                    if (deadline && *deadline <= std::chrono::steady_clock::now()) {
                        return {};
                    }
                    continue;
                }
                if (count == 0 && deadline && *deadline > std::chrono::steady_clock::now()) {
                    continue;
                }
                for (int index = 0; index < count; ++index) {
                    const auto& occurrence = native_[static_cast<std::size_t>(index)];
                    // epoll_event is packed on some architectures. Copy the
                    // token before passing it to a reference-taking API.
                    const std::uint64_t token = occurrence.data.u64;
                    if (token == 0) {
                        if ((occurrence.events & (EPOLLERR | EPOLLHUP)) != 0) {
                            return std::unexpected(std::make_error_code(std::errc::io_error));
                        }
                        continue; // Wake source, never application readiness.
                    }
                    const auto found = groups_.find(token);
                    if (found == groups_.end()) {
                        continue; // Stale group token, never a reused fd number.
                    }
                    const auto events = typed_events(occurrence.events);
                    for (const auto& [id, interest] : found->second.subscriptions) {
                        const auto report = events & (interest | io_events::error | io_events::hangup);
                        if (any(report)) {
                            if (prepared_ && ready.size() == ready.capacity()) {
                                return std::unexpected(make_error_code(runtime_errc::capacity_exhausted));
                            }
                            ready.push_back({id, report});
                        }
                    }
                }
                return {};
            }
        } catch (const std::bad_alloc&) {
            return std::unexpected(make_error_code(runtime_errc::allocation_failed));
        }
    }

    auto retire(registration_id id) -> result<void> override {
        const auto group = find_id(id);
        if (group == groups_.end()) {
            return {};
        }
        if (group->second.subscriptions.size() == 1) {
            auto removed = configure(EPOLL_CTL_DEL, group->first, group->second);
            if (removed) {
                groups_.erase(group);
            }
            return removed;
        }
        auto extracted = group->second.subscriptions.extract(id);
        auto changed = configure(EPOLL_CTL_MOD, group->first, group->second);
        if (!changed) {
            group->second.subscriptions.insert(std::move(extracted));
        }
        return changed;
    }

    auto attach_wake(borrowed_fd fd) -> result<void> override {
        if (!epoll_ || wake_ || !fd) {
            return std::unexpected(make_error_code(runtime_errc::invalid_argument));
        }
        epoll_event event{};
        event.events = EPOLLIN;
        event.data.u64 = 0;
        int outcome;
        do {
            outcome = ::epoll_ctl(epoll_.native_handle(), EPOLL_CTL_ADD, fd.native_handle(), &event);
        } while (outcome == -1 && errno == EINTR);
        result<void> installed;
        if (outcome == -1) {
            installed = std::unexpected(system_error_from_errno(errno));
        }
        if (installed) {
            wake_ = fd;
        }
        return installed;
    }

    auto shutdown() noexcept -> void override {
        (void)epoll_.reset();
        groups_.clear();
        wake_ = {};
    }

private:
    [[nodiscard]] auto find_id(registration_id id) -> group_map::iterator {
        return std::find_if(groups_.begin(), groups_.end(),
            [id](const auto& entry) { return entry.second.subscriptions.contains(id); });
    }

    [[nodiscard]] auto configure(int operation, std::uint64_t token,
                                 const descriptor_group& group) noexcept -> result<void> {
        epoll_event event{};
        event.events = native_interest(group.mask());
        event.data.u64 = token;
        int outcome;
        do {
            outcome = ::epoll_ctl(epoll_.native_handle(), operation, group.fd, &event);
        } while (outcome == -1 && errno == EINTR);
        if (outcome == -1) {
            return std::unexpected(system_error_from_errno(errno));
        }
        return {};
    }

    unique_fd epoll_;
    const epoll_wait_function wait_call_;
    group_map groups_;
    std::vector<epoll_event> native_;
    borrowed_fd wake_;
    bool prepared_{false};
    std::uint64_t next_token_{1};
};

} // namespace

auto make_epoll_backend(epoll_wait_function wait_call) -> result<std::unique_ptr<wait_backend>> {
    if (!wait_call) {
        return std::unexpected(make_error_code(runtime_errc::invalid_argument));
    }
    const int raw = ::epoll_create1(EPOLL_CLOEXEC);
    if (raw == -1) {
        return std::unexpected(system_error_from_errno(errno));
    }
    auto fd = unique_fd::adopt(raw);
    if (!fd) {
        (void)::close(raw);
        return std::unexpected(fd.error());
    }
    try {
        return std::make_unique<epoll_backend>(std::move(*fd), wait_call);
    } catch (const std::bad_alloc&) {
        return std::unexpected(make_error_code(runtime_errc::allocation_failed));
    }
}

} // namespace tinyevent::detail
