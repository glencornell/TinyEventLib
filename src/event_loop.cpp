#include <tinyevent/event_loop.hpp>
#include <tinyevent/detail/callback.hpp>
#include <tinyevent/detail/linux/poll_backend.hpp>
#include <tinyevent/detail/linux/epoll_backend.hpp>
#include <tinyevent/detail/registration_registry.hpp>
#include <tinyevent/detail/submission_state.hpp>
#include <tinyevent/detail/wait_backend.hpp>

#include <algorithm>
#include <chrono>
#include <exception>
#include <map>
#include <new>
#include <system_error>
#include <thread>
#include <utility>

namespace tinyevent {
struct event_loop::impl {
    struct timer_entry {
        task callback;
        std::optional<clock_type::duration> period;
    };

    impl(loop_config config_, std::unique_ptr<detail::wait_backend> backend_,
         detail::clock_source clock_, std::shared_ptr<detail::submission_state> submission_)
        : config(config_), submission(std::move(submission_)), backend(std::move(backend_)),
          clock(std::move(clock_)), readiness(config.registration_capacity),
          timers(config.registration_capacity) {}

    const loop_config config;
    const std::thread::id owner{std::this_thread::get_id()};
    // A backend borrows submission's wake descriptor. Member destruction
    // must also preserve this order if construction/setup fails before run.
    std::shared_ptr<detail::submission_state> submission;
    std::unique_ptr<detail::wait_backend> backend;
    detail::clock_source clock;
    detail::registration_registry<detail::ready_callback> readiness;
    detail::registration_registry<timer_entry> timers;
    std::multimap<std::chrono::steady_clock::time_point, registration_id> deadlines;
    detail::ready_batch pending_ready;
    std::size_t ready_index{0};
    loop_state state{loop_state::ready};
    bool executing{false};
    bool sealed{false};

    [[nodiscard]] auto on_owner() const noexcept -> bool {
        return owner == std::this_thread::get_id();
    }

    auto finish_stop() noexcept -> void {
        // A captured object's destructor may try to call back into the loop.
        // Reject any admission or execution before destroying queued tasks.
        if (state == loop_state::stopped) {
            return;
        }
        state = loop_state::stopped;
        submission->begin_stop();
        backend->shutdown();
        submission->close();
        deadlines.clear();
        pending_ready.clear();
        ready_index = 0;
        // Shut down registered callbacks only after active dispatch returned.
        // Backend shutdown happens before releasing any callback storage.
        (void)readiness.shutdown();
        (void)timers.shutdown();
    }

    [[nodiscard]] auto admit() const -> result<void> {
        if (!on_owner()) {
            return std::unexpected(make_error_code(runtime_errc::wrong_thread));
        }
        if (state == loop_state::stopped) {
            return std::unexpected(make_error_code(runtime_errc::stopped));
        }
        if (state == loop_state::stopping || submission->stop_requested()) {
            return std::unexpected(make_error_code(runtime_errc::stopping));
        }
        return {};
    }

    [[nodiscard]] auto admit_registration() const -> result<void> {
        if (auto admitted = admit(); !admitted) {
            return admitted;
        }
        if (sealed) {
            return std::unexpected(make_error_code(runtime_errc::unsupported_operation));
        }
        return {};
    }

    [[nodiscard]] auto retire() -> result<void> {
        // Cancelled timer entries are removed before calculating a wait deadline.
        for (auto it = deadlines.begin(); it != deadlines.end();) {
            if (!timers.live(it->second)) {
                it = deadlines.erase(it);
            } else {
                ++it;
            }
        }
        auto timer_result = timers.collect_retired();
        if (!timer_result) {
            return std::unexpected(timer_result.error());
        }
        auto ready_result = readiness.collect_retired(
            [this](registration_id id) { return backend->retire(id); });
        if (!ready_result) {
            return std::unexpected(ready_result.error());
        }
        return {};
    }

    [[nodiscard]] auto keep_running() -> bool {
        if (state == loop_state::running && submission->stop_requested()) {
            state = loop_state::stopping;
        }
        return state == loop_state::running;
    }

    [[nodiscard]] auto turn(bool nonblocking) -> result<void> {
        if (!keep_running()) {
            return {};
        }
        if (auto retired = retire(); !retired) {
            return retired;
        }
        if (!keep_running()) {
            return {};
        }

        // Retain an unfinished ready batch across turns. Do not lose events or
        // take another potentially blocking wait while ready work is pending.
        if (ready_index == pending_ready.size()) {
            detail::wait_deadline deadline;
            if (nonblocking || submission->pending() != 0) {
                deadline = clock();
            } else if (!deadlines.empty()) {
                deadline = deadlines.begin()->first;
            }
            auto ready = backend->wait_into(deadline, pending_ready);
            if (!ready) {
                return std::unexpected(ready.error());
            }
            ready_index = 0;
        }

        // Consume the coalesced wake before claiming the bounded task snapshot.
        if (auto drained = submission->drain_wake(); !drained) {
            return drained;
        }
        if (!keep_running()) {
            return {};
        }
        // Task arrivals during the task batch wait for the next turn.
        const auto limit = std::min(config.tasks_per_turn, submission->pending());
        for (std::size_t i = 0; i < limit && keep_running(); ++i) {
            task work = submission->claim();
            if (!work) {
                break;
            }
            auto invoked = detail::invoke_callback(work);
            if (!invoked) {
                return std::unexpected(invoked.error());
            }
        }

        const auto ready_limit = std::min(config.readiness_per_turn,
                                          pending_ready.size() - ready_index);
        for (std::size_t i = 0; i < ready_limit && keep_running(); ++i) {
            const auto notification = pending_ready[ready_index++];
            if (!notification.id) {
                continue; // A successful interest update invalidated this snapshot.
            }
            auto invoked = readiness.dispatch(notification.id,
                [events = notification.events](detail::ready_callback& callback) {
                    return callback(events);
                });
            if (!invoked) {
                return std::unexpected(invoked.error());
            }
        }

        // The due-time snapshot keeps a turn bounded. A recurring timer
        // advances beyond callback completion, preserving its original phase.
        const auto now = clock();
        for (std::size_t i = 0; i < config.timers_per_turn &&
             keep_running() && !deadlines.empty() &&
             deadlines.begin()->first <= now; ++i) {
            auto deadline = deadlines.extract(deadlines.begin());
            const auto id = deadline.mapped();
            const auto previous = deadline.key();
            std::optional<clock_type::duration> period;
            auto invoked = timers.dispatch(id, [&period](timer_entry& entry) {
                period = entry.period;
                return detail::invoke_callback(entry.callback);
            });
            if (!invoked) {
                timers.cancel(id);
                return std::unexpected(invoked.error());
            }
            if (*invoked && period && timers.live(id) && keep_running()) {
                const auto next = detail::next_periodic_deadline(
                    previous, std::max(now, clock()), *period);
                if (!next) {
                    timers.cancel(id);
                    return std::unexpected(next.error());
                }
                deadline.key() = *next;
                // Reuse the existing schedule node; no allocation is required
                // just to move a live periodic timer to its next deadline.
                deadlines.insert(std::move(deadline));
            } else {
                timers.cancel(id);
            }
        }
        (void)keep_running();
        return retire();
    }
};

event_loop::event_loop(std::unique_ptr<impl> data) noexcept
    : data_(std::move(data)) {}

event_loop::~event_loop() noexcept {
    // Destruction must not race other operations or occur inside a callback.
    if (data_->executing ||
        (!data_->on_owner() && data_->state != loop_state::stopped)) {
        // A live loop's callback and borrowed-resource teardown belongs to
        // the owner. A synchronized handoff of a stopped loop is harmless.
        std::terminate();
    }
    data_->finish_stop();
}

auto event_loop::create(loop_config config) -> result<std::unique_ptr<event_loop>> {
    try {
        result<std::unique_ptr<detail::wait_backend>> backend =
            std::unexpected(make_error_code(runtime_errc::invalid_argument));
        switch (config.backend) {
        case backend_kind::poll: backend = detail::make_poll_backend(); break;
        case backend_kind::epoll: backend = detail::make_epoll_backend(); break;
        }
        if (!backend) {
            return std::unexpected(backend.error());
        }
        return create_with_backend(config, std::move(*backend),
                                   []() noexcept { return clock_type::now(); });
    } catch (const std::bad_alloc&) {
        return std::unexpected(make_error_code(runtime_errc::allocation_failed));
    } catch (const std::system_error& error) {
        return std::unexpected(error.code());
    }
}

auto event_loop::create_with_backend(
    loop_config config, std::unique_ptr<detail::wait_backend> backend,
    detail::clock_source clock) -> result<std::unique_ptr<event_loop>> {
    if (!backend || !clock || config.task_capacity == 0 || config.tasks_per_turn == 0 ||
        config.registration_capacity == 0 || config.readiness_per_turn == 0 ||
        config.timers_per_turn == 0 ||
        (config.profile != runtime_profile::general && config.profile != runtime_profile::bounded)) {
        return std::unexpected(make_error_code(runtime_errc::invalid_argument));
    }
    try {
        auto submission = detail::submission_state::create(config.task_capacity);
        if (!submission) {
            return std::unexpected(submission.error());
        }
        // Declare after submission so a failed attachment or impl allocation
        // destroys the backend before it releases the borrowed wake fd.
        auto owned_backend = std::move(backend);
        auto attached = owned_backend->attach_wake((*submission)->wake_descriptor());
        if (!attached) {
            return std::unexpected(attached.error());
        }
        auto data = std::make_unique<impl>(config, std::move(owned_backend), std::move(clock),
                                          std::move(*submission));
        if (config.profile == runtime_profile::bounded) {
            if (config.registration_capacity > data->pending_ready.max_size()) {
                return std::unexpected(make_error_code(runtime_errc::capacity_exhausted));
            }
            if (auto prepared = data->backend->prepare(config.registration_capacity); !prepared) {
                return std::unexpected(prepared.error());
            }
            data->pending_ready.reserve(config.registration_capacity);
        }
        return std::unique_ptr<event_loop>{new event_loop(std::move(data))};
    } catch (const std::bad_alloc&) {
        return std::unexpected(make_error_code(runtime_errc::allocation_failed));
    }
}

auto event_loop::state() const noexcept -> result<loop_state> {
    if (!data_->on_owner()) {
        return std::unexpected(make_error_code(runtime_errc::wrong_thread));
    }
    return data_->state;
}

auto event_loop::post(task work) -> result<void> {
    if (auto admitted = data_->admit(); !admitted) {
        return admitted;
    }
    return sender().post(std::move(work));
}

auto event_loop::sender() const noexcept -> submission_handle {
    return submission_handle{data_->submission};
}

auto event_loop::watch(
    borrowed_fd fd, io_events interest, io_callback callback) -> result<registration> {
    if (auto admitted = data_->admit_registration(); !admitted) {
        return std::unexpected(admitted.error());
    }
    if (!callback) {
        return std::unexpected(make_error_code(runtime_errc::invalid_argument));
    }
    try {
        return detail::event_loop_access::watch_internal(*this, fd, interest,
            [callback = std::move(callback)](io_events events) mutable {
                return detail::invoke_callback(callback, events);
            });
    } catch (const std::bad_alloc&) {
        return std::unexpected(make_error_code(runtime_errc::allocation_failed));
    }
}

auto detail::event_loop_access::watch_internal(
    event_loop& loop, borrowed_fd fd, io_events interest, ready_callback callback)
    -> result<registration> {
    auto& data = *loop.data_;
    if (auto admitted = data.admit_registration(); !admitted) {
        return std::unexpected(admitted.error());
    }
    if (!fd || !valid_interest(interest) || !callback) {
        return std::unexpected(make_error_code(runtime_errc::invalid_argument));
    }
    auto registered = data.readiness.add(std::move(callback));
    if (!registered) {
        return registered;
    }
    const auto id = registered->id();
    auto installed = data.backend->add(id, fd, interest);
    if (!installed) {
        data.readiness.rollback_unpublished(id);
        return std::unexpected(installed.error());
    }
    return registered;
}

auto event_loop::unwatch(registration& handle) -> result<void> {
    // Detachment is cleanup, not admission. Allow it during stopping before
    // the owner shuts down the backend.
    if (!data_->on_owner()) {
        return std::unexpected(make_error_code(runtime_errc::wrong_thread));
    }
    if (data_->state == loop_state::stopped) {
        return std::unexpected(make_error_code(runtime_errc::stopped));
    }
    if (!data_->readiness.owns(handle)) {
        return std::unexpected(make_error_code(runtime_errc::invalid_registration));
    }
    auto retired = data_->backend->retire(handle.id());
    if (!retired) {
        return retired;
    }
    return handle.cancel();
}

auto event_loop::update_watch(const registration& handle, io_events interest) -> result<void> {
    if (auto admitted = data_->admit(); !admitted) {
        return admitted;
    }
    if (!detail::valid_interest(interest)) {
        return std::unexpected(make_error_code(runtime_errc::invalid_argument));
    }
    if (!data_->readiness.owns_live(handle)) {
        return std::unexpected(make_error_code(runtime_errc::invalid_registration));
    }
    auto updated = data_->backend->update(handle.id(), interest);
    if (!updated) {
        return updated;
    }
    for (auto i = data_->ready_index; i < data_->pending_ready.size(); ++i) {
        if (data_->pending_ready[i].id == handle.id()) {
            data_->pending_ready[i].id = {};
        }
    }
    return {};
}

auto event_loop::run() -> result<void> {
    return execute(false);
}

auto event_loop::run_once() -> result<void> {
    return execute(true);
}

auto event_loop::execute(bool single_turn) -> result<void> {
    if (!data_->on_owner()) {
        return std::unexpected(make_error_code(runtime_errc::wrong_thread));
    }
    if (data_->executing) {
        return std::unexpected(make_error_code(runtime_errc::reentrant_dispatch));
    }
    if (data_->state == loop_state::stopped) {
        return std::unexpected(make_error_code(runtime_errc::stopped));
    }
    data_->sealed = data_->config.profile == runtime_profile::bounded;
    data_->executing = true;
    data_->state = loop_state::running;

    result<void> outcome;
    try {
        do {
            outcome = data_->turn(single_turn);
            if (outcome) {
                (void)data_->keep_running();
            }
        } while (outcome && !single_turn && data_->state == loop_state::running);
    } catch (const std::bad_alloc&) {
        outcome = std::unexpected(make_error_code(runtime_errc::allocation_failed));
    } catch (const std::system_error& error) {
        outcome = std::unexpected(error.code());
    } catch (...) {
        outcome = std::unexpected(make_error_code(runtime_errc::invalid_state));
    }

    if (!outcome || data_->state == loop_state::stopping) {
        data_->finish_stop();
    } else {
        data_->state = loop_state::ready;
    }
    data_->executing = false;
    return outcome;
}

auto event_loop::stop() -> result<void> {
    if (!data_->on_owner()) {
        return std::unexpected(make_error_code(runtime_errc::wrong_thread));
    }
    switch (data_->state) {
    case loop_state::ready:
        data_->finish_stop();
        break;
    case loop_state::running:
        data_->submission->begin_stop();
        data_->state = loop_state::stopping;
        break;
    case loop_state::stopping:
    case loop_state::stopped:
        break;
    }
    return {};
}

auto detail::event_loop_access::registration_admission(event_loop& loop) -> result<void> {
    return loop.data_->admit_registration();
}

auto detail::event_loop_access::bounded(event_loop& loop) -> bool {
    return loop.data_->config.profile == runtime_profile::bounded;
}

auto detail::event_loop_access::running(event_loop& loop) -> bool {
    return loop.data_->keep_running();
}

auto detail::event_loop_access::register_ready(
    event_loop& loop, io_callback callback) -> result<registration> {
    auto& data = *loop.data_;
    if (auto admitted = data.admit_registration(); !admitted) {
        return std::unexpected(admitted.error());
    }
    if (!callback) {
        return std::unexpected(make_error_code(runtime_errc::invalid_argument));
    }
    try {
        return data.readiness.add(ready_callback{
            [callback = std::move(callback)](io_events events) mutable {
                return invoke_callback(callback, events);
            }});
    } catch (const std::bad_alloc&) {
        return std::unexpected(make_error_code(runtime_errc::allocation_failed));
    }
}

auto event_loop::schedule_at(clock_type::time_point deadline, task callback)
    -> result<registration> {
    return schedule_timer(deadline, {}, std::move(callback));
}

auto event_loop::schedule_relative(
    clock_type::duration delay, bool periodic, task callback) -> result<registration> {
    if (auto admitted = data_->admit_registration(); !admitted) {
        return std::unexpected(admitted.error());
    }
    if (!callback || (periodic && delay <= clock_type::duration::zero())) {
        return std::unexpected(make_error_code(runtime_errc::invalid_argument));
    }
    auto deadline = detail::add_positive_duration(data_->clock(), delay);
    if (!deadline) {
        return std::unexpected(deadline.error());
    }
    return schedule_timer(*deadline, periodic ? std::optional{delay} : std::nullopt,
                          std::move(callback));
}

auto event_loop::schedule_timer(
    clock_type::time_point deadline, std::optional<clock_type::duration> period, task callback)
    -> result<registration> {
    if (auto admitted = data_->admit_registration(); !admitted) {
        return std::unexpected(admitted.error());
    }
    if (!callback) {
        return std::unexpected(make_error_code(runtime_errc::invalid_argument));
    }
    auto registered = data_->timers.add(impl::timer_entry{std::move(callback), period});
    if (!registered) {
        return registered;
    }
    try {
        data_->deadlines.emplace(deadline, registered->id());
    } catch (const std::bad_alloc&) {
        data_->timers.rollback_unpublished(registered->id());
        return std::unexpected(make_error_code(runtime_errc::allocation_failed));
    }
    return registered;
}

} // namespace tinyevent
