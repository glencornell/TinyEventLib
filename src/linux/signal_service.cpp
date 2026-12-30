#include <tinyevent/linux/signal_service.hpp>
#include <tinyevent/detail/callback.hpp>
#include <tinyevent/detail/registration_registry.hpp>
#include <tinyevent/detail/wait_backend.hpp>

#include <atomic>
#include <cerrno>
#include <csignal>
#include <exception>
#include <map>
#include <new>
#include <pthread.h>
#include <sys/signalfd.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

namespace tinyevent {
namespace {

std::atomic<bool> coordinator_active{false};

// Explicit application-control subset; no synchronous fault, uncatchable,
// real-time, job-control, or library-internal signals.
[[nodiscard]] auto supported_signal(int signal) noexcept -> bool {
    switch (signal) {
    case SIGINT: case SIGTERM: case SIGHUP: case SIGQUIT: case SIGUSR1: case SIGUSR2:
        return true;
    default:
        return false;
    }
}

} // namespace

struct signal_service::impl {
    impl(event_loop& loop_, signal_config config_)
        : loop(loop_), config(config_), subscriptions(config.subscription_capacity) {}

    event_loop& loop;
    const signal_config config;
    const std::thread::id owner{std::this_thread::get_id()};
    sigset_t managed{};
    sigset_t previous{};
    bool owns_slot{false};
    bool mask_installed{false};
    bool closing{false};
    bool draining{false};
    unique_fd descriptor;
    registration watch;
    detail::registration_registry<signal_callback> subscriptions;
    std::multimap<int, registration_id> index;
    std::vector<registration_id> snapshot;

    [[nodiscard]] auto collect() -> result<void> {
        for (auto it = index.begin(); it != index.end();) {
            if (!subscriptions.live(it->second)) {
                it = index.erase(it);
            } else {
                ++it;
            }
        }
        auto retired = subscriptions.collect_retired();
        if (!retired) {
            return std::unexpected(retired.error());
        }
        return {};
    }

    [[nodiscard]] auto drain(io_events events) -> result<void> {
        if (any(events & (io_events::error | io_events::hangup | io_events::invalid))) {
            return std::unexpected(std::make_error_code(std::errc::io_error));
        }
        if (!any(events & io_events::readable)) {
            return {};
        }
        draining = true;
        struct guard {
            bool& active;
            ~guard() { active = false; }
        } reset{draining};
        if (auto retired = collect(); !retired) {
            return retired;
        }

        for (std::size_t count = 0; count < config.signals_per_turn &&
             detail::event_loop_access::running(loop); ++count) {
            signalfd_siginfo info{};
            ssize_t bytes;
            do {
                bytes = ::read(descriptor.native_handle(), &info, sizeof(info));
            } while (bytes == -1 && errno == EINTR);
            if (bytes == -1) {
                const auto error = errno;
                if (error == EAGAIN || error == EWOULDBLOCK) {
                    return collect();
                }
                return std::unexpected(system_error_from_errno(error));
            }
            if (bytes != static_cast<ssize_t>(sizeof(info))) {
                return std::unexpected(std::make_error_code(std::errc::io_error));
            }
            const int signal = static_cast<int>(info.ssi_signo);
            if (!supported_signal(signal) || ::sigismember(&managed, signal) != 1) {
                return std::unexpected(make_error_code(runtime_errc::invalid_state));
            }

            // A subscription created by a callback is eligible for the next
            // signal record, not the current one. Snapshot tokens, never
            // references into mutable callback storage.
            const auto range = index.equal_range(signal);
            snapshot.clear();
            for (auto it = range.first; it != range.second; ++it) {
                if (detail::event_loop_access::bounded(loop) && snapshot.size() == snapshot.capacity()) {
                    return std::unexpected(make_error_code(runtime_errc::capacity_exhausted));
                }
                snapshot.push_back(it->second);
            }
            for (auto id : snapshot) {
                if (!detail::event_loop_access::running(loop)) {
                    break;
                }
                auto invoked = subscriptions.dispatch(id, [signal](signal_callback& callback) {
                    return detail::invoke_callback(callback, signal);
                });
                if (!invoked) {
                    return std::unexpected(invoked.error());
                }
            }
            if (auto retired = collect(); !retired) {
                return retired;
            }
        }
        return collect();
    }
};

signal_service::signal_service(std::unique_ptr<impl> data) noexcept : data_(std::move(data)) {}

signal_service::~signal_service() noexcept {
    if (data_->owns_slot) {
        // Wrong-thread destruction or destruction in a dispatch callback
        // cannot safely restore a thread-local mask. Do not silently leak it.
        if (!close()) {
            std::terminate();
        }
    }
}

auto signal_service::create(
    event_loop& loop, std::span<const int> managed, signal_config config)
    -> result<std::unique_ptr<signal_service>> {
    auto state = loop.state();
    if (!state) {
        return std::unexpected(state.error());
    }
    if (*state != loop_state::ready) {
        return std::unexpected(make_error_code(runtime_errc::invalid_state));
    }
    if (auto admitted = detail::event_loop_access::registration_admission(loop); !admitted) {
        return std::unexpected(admitted.error());
    }
    if (managed.empty() || config.subscription_capacity == 0 || config.signals_per_turn == 0) {
        return std::unexpected(make_error_code(runtime_errc::invalid_argument));
    }
    try {
        auto service = std::unique_ptr<signal_service>(
            new signal_service(std::make_unique<impl>(loop, config)));
        auto& data = *service->data_;
        if (detail::event_loop_access::bounded(loop)) {
            if (config.subscription_capacity > data.snapshot.max_size()) {
                return std::unexpected(make_error_code(runtime_errc::capacity_exhausted));
            }
            data.snapshot.reserve(config.subscription_capacity);
        }
        if (::sigemptyset(&data.managed) == -1) {
            return std::unexpected(system_error_from_errno(errno));
        }
        for (const int signal : managed) {
            if (!supported_signal(signal) || ::sigismember(&data.managed, signal) == 1) {
                return std::unexpected(make_error_code(runtime_errc::invalid_argument));
            }
            if (::sigaddset(&data.managed, signal) == -1) {
                return std::unexpected(system_error_from_errno(errno));
            }
        }
        bool expected = false;
        if (!coordinator_active.compare_exchange_strong(expected, true)) {
            return std::unexpected(make_error_code(runtime_errc::invalid_state));
        }
        data.owns_slot = true;
        const int mask_error = ::pthread_sigmask(SIG_BLOCK, &data.managed, &data.previous);
        if (mask_error != 0) {
            return std::unexpected(system_error_from_errno(mask_error));
        }
        data.mask_installed = true;
        const int raw = ::signalfd(-1, &data.managed, SFD_NONBLOCK | SFD_CLOEXEC);
        if (raw == -1) {
            return std::unexpected(system_error_from_errno(errno));
        }
        auto owned = unique_fd::adopt(raw);
        if (!owned) {
            (void)::close(raw);
            return std::unexpected(owned.error());
        }
        data.descriptor = std::move(*owned);
        auto watched = detail::event_loop_access::watch_internal(loop,
            data.descriptor.borrow(), io_events::readable,
            [pointer = &data](io_events events) { return pointer->drain(events); });
        if (!watched) {
            return std::unexpected(watched.error());
        }
        data.watch = std::move(*watched);
        return service;
    } catch (const std::bad_alloc&) {
        return std::unexpected(make_error_code(runtime_errc::allocation_failed));
    }
}

auto signal_service::subscribe(int signal, signal_callback callback) -> result<registration> {
    auto& data = *data_;
    if (data.owner != std::this_thread::get_id()) {
        return std::unexpected(make_error_code(runtime_errc::wrong_thread));
    }
    if (!data.owns_slot || data.closing) {
        return std::unexpected(make_error_code(runtime_errc::stopped));
    }
    if (auto admitted = detail::event_loop_access::registration_admission(data.loop); !admitted) {
        return std::unexpected(admitted.error());
    }
    if (!callback || !supported_signal(signal) || ::sigismember(&data.managed, signal) != 1) {
        return std::unexpected(make_error_code(runtime_errc::invalid_argument));
    }
    if (!data.draining) {
        if (auto retired = data.collect(); !retired) {
            return std::unexpected(retired.error());
        }
    }
    auto subscribed = data.subscriptions.add(std::move(callback));
    if (!subscribed) {
        return subscribed;
    }
    try {
        data.index.emplace(signal, subscribed->id());
    } catch (const std::bad_alloc&) {
        data.subscriptions.rollback_unpublished(subscribed->id());
        return std::unexpected(make_error_code(runtime_errc::allocation_failed));
    }
    return subscribed;
}

auto signal_service::close() -> result<void> {
    auto& data = *data_;
    if (data.owner != std::this_thread::get_id()) {
        return std::unexpected(make_error_code(runtime_errc::wrong_thread));
    }
    if (!data.owns_slot) {
        return {};
    }
    if (data.closing) {
        return std::unexpected(make_error_code(runtime_errc::invalid_state));
    }
    const auto state = data.loop.state();
    if (!state || *state == loop_state::running || *state == loop_state::stopping) {
        return std::unexpected(make_error_code(runtime_errc::invalid_state));
    }
    data.closing = true;
    struct close_guard {
        bool& flag;
        ~close_guard() { flag = false; }
    } guard{data.closing};
    if (data.watch.active()) {
        auto detached = data.loop.unwatch(data.watch);
        if (!detached) {
            return detached; // Leave mask/descriptor owned; stop loop then retry.
        }
    }
    (void)data.subscriptions.shutdown();
    data.index.clear();
    auto closed = data.descriptor.reset();
    if (data.mask_installed) {
        const int error = ::pthread_sigmask(SIG_SETMASK, &data.previous, nullptr);
        if (error != 0) {
            return std::unexpected(system_error_from_errno(error));
        }
        data.mask_installed = false;
    }
    data.owns_slot = false;
    coordinator_active.store(false);
    return closed;
}

} // namespace tinyevent
