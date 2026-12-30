#pragma once

#include <tinyevent/detail/registration_state.hpp>
#include <tinyevent/registration.hpp>
#include <tinyevent/result.hpp>

#include <cstddef>
#include <exception>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <new>
#include <thread>
#include <type_traits>
#include <utility>

namespace tinyevent::detail {

// Internal owner-thread registry for runtime payloads (I/O, timers, etc.).
// IDs are never reused within one registry lifetime. Cancelled records are
// retained until an explicit safe retirement point; active callback state is
// retained even if the callback cancels itself or another registration.
template<typename Payload>
class registration_registry {
    static_assert(std::is_nothrow_move_constructible_v<Payload>);
    static_assert(std::is_nothrow_destructible_v<Payload>);

    struct record {
        std::shared_ptr<registration_state> state;
        Payload payload;
    };
    using record_map = std::map<registration_id, record>;

public:
    explicit registration_registry(
        std::size_t capacity = std::numeric_limits<std::size_t>::max()) noexcept
        : owner_(std::this_thread::get_id()), capacity_(capacity) {}

    registration_registry(const registration_registry&) = delete;
    auto operator=(const registration_registry&) -> registration_registry& = delete;
    registration_registry(registration_registry&&) = delete;
    auto operator=(registration_registry&&) -> registration_registry& = delete;

    ~registration_registry() noexcept {
        // Destruction must not race owner-thread activities or recursively
        // destroy the registry while an active callback is using it.
        if (dispatching_) {
            std::terminate();
        }
        stopped_ = true;
        invalidate_all();
        // Destroy payloads only after detaching them from the live registry.
        record_map detached;
        detached.swap(records_);
    }

    [[nodiscard]] auto add(Payload payload) -> result<registration> {
        if (!on_owner_thread()) {
            return std::unexpected(make_error_code(runtime_errc::wrong_thread));
        }
        if (stopped_) {
            return std::unexpected(make_error_code(runtime_errc::stopped));
        }
        if (records_.size() >= capacity_ || next_id_ == 0) {
            return std::unexpected(make_error_code(runtime_errc::capacity_exhausted));
        }

        const registration_id id{next_id_};
        try {
            auto state = std::make_shared<registration_state>(owner_);
            const auto [position, inserted] =
                records_.try_emplace(id, state, std::move(payload));
            (void)position;
            if (!inserted) {
                std::terminate(); // Monotonic identifier invariant.
            }
            ++next_id_; // Unsigned wrap to zero permanently exhausts the IDs.
            return registration{id, state};
        } catch (const std::bad_alloc&) {
            return std::unexpected(make_error_code(runtime_errc::allocation_failed));
        }
    }

    // true = dispatched, false = absent or cancelled. The visitor is an
    // internal adapter; it runs application code through the callback boundary.
    template<typename Visitor>
        requires std::is_invocable_r_v<result<void>, Visitor&&, Payload&>
    [[nodiscard]] auto dispatch(registration_id id, Visitor&& visitor) -> result<bool> {
        if (!on_owner_thread()) {
            return std::unexpected(make_error_code(runtime_errc::wrong_thread));
        }
        if (dispatching_) {
            return std::unexpected(make_error_code(runtime_errc::reentrant_dispatch));
        }
        if (stopped_) {
            return std::unexpected(make_error_code(runtime_errc::stopped));
        }
        const auto position = records_.find(id);
        if (position == records_.end() || !position->second.state->claim()) {
            return false;
        }

        dispatching_ = true;
        struct dispatch_guard {
            registration_state& state;
            bool& dispatching;
            ~dispatch_guard() noexcept {
                state.finish();
                dispatching = false;
            }
        } guard{*position->second.state, dispatching_};

        try {
            auto invoked = std::invoke_r<result<void>>(
                std::forward<Visitor>(visitor), position->second.payload);
            if (!invoked) {
                return std::unexpected(invoked.error());
            }
            return true;
        } catch (const std::bad_alloc&) {
            return std::unexpected(make_error_code(runtime_errc::allocation_failed));
        } catch (...) {
            return std::unexpected(make_error_code(runtime_errc::callback_failed));
        }
    }

    // Internal owner-thread-only queries and cancellation by stable identity.
    [[nodiscard]] auto live(registration_id id) const noexcept -> bool {
        const auto it = records_.find(id);
        return it != records_.end() && it->second.state->live();
    }

    auto cancel(registration_id id) noexcept -> void {
        const auto it = records_.find(id);
        if (it != records_.end()) {
            it->second.state->cancel();
        }
    }

    // IDs are local to a registry. Validate the control block, not just the
    // numeric ID, before applying a public handle to this registry.
    [[nodiscard]] auto owns(const registration& handle) const noexcept -> bool {
        const auto state = handle.state_.lock();
        if (!state) {
            return false;
        }
        const auto it = records_.find(handle.id_);
        return it != records_.end() && it->second.state == state;
    }

    [[nodiscard]] auto owns_live(const registration& handle) const noexcept -> bool {
        return owns(handle) && live(handle.id());
    }

    // Roll back a just-created record which was never published to a caller
    // or installed in a backend. This can run during another callback.
    auto rollback_unpublished(registration_id id) noexcept -> void {
        const auto it = records_.find(id);
        if (it != records_.end()) {
            it->second.state->cancel();
            auto removed = records_.extract(it);
            (void)removed;
        }
    }

    // Called after dispatch and backend retirement. Detach nodes before
    // destroying callback captures; their destructors may cancel other handles.
    [[nodiscard]] auto collect_retired() -> result<std::size_t> {
        return collect_retired([](registration_id) -> result<void> { return {}; });
    }

    template<typename Retire>
    [[nodiscard]] auto collect_retired(Retire&& retire) -> result<std::size_t> {
        if (!on_owner_thread()) {
            return std::unexpected(make_error_code(runtime_errc::wrong_thread));
        }
        if (dispatching_) {
            return std::unexpected(make_error_code(runtime_errc::reentrant_dispatch));
        }
        record_map retired;
        for (auto it = records_.begin(); it != records_.end();) {
            if (!it->second.state->live()) {
                auto outcome = std::invoke(retire, it->first);
                if (!outcome) {
                    return std::unexpected(outcome.error());
                }
                auto node = records_.extract(it++);
                retired.insert(std::move(node));
            } else {
                ++it;
            }
        }
        return retired.size();
    }

    // Confines shutdown to the owner. A callback may request shutdown, but
    // reclaiming its storage must wait until dispatch returns.
    [[nodiscard]] auto shutdown() -> result<void> {
        if (!on_owner_thread()) {
            return std::unexpected(make_error_code(runtime_errc::wrong_thread));
        }
        stopped_ = true;
        invalidate_all();
        if (!dispatching_) {
            auto retired = collect_retired();
            if (!retired) {
                return std::unexpected(retired.error());
            }
        }
        return {};
    }

private:
    [[nodiscard]] auto on_owner_thread() const noexcept -> bool {
        return std::this_thread::get_id() == owner_;
    }

    auto invalidate_all() noexcept -> void {
        for (auto& [id, entry] : records_) {
            (void)id;
            entry.state->cancel();
        }
    }

    const std::thread::id owner_;
    const std::size_t capacity_;
    std::uint64_t next_id_{1};
    bool dispatching_{false};
    bool stopped_{false};
    record_map records_;
};

} // namespace tinyevent::detail
