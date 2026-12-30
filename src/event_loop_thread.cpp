#include <tinyevent/event_loop_thread.hpp>

#include <exception>
#include <future>
#include <new>
#include <optional>
#include <stop_token>
#include <system_error>
#include <thread>
#include <utility>

namespace tinyevent {
namespace {

using startup_promise = std::promise<result<submission_handle>>;
using completion_promise = std::promise<result<void>>;

[[nodiscard]] auto initialize_loop(loop_initializer& initialize, event_loop& loop) -> result<void> {
    if (!initialize) {
        return {};
    }
    try {
        return initialize(loop);
    } catch (const std::bad_alloc&) {
        return std::unexpected(make_error_code(runtime_errc::allocation_failed));
    } catch (...) {
        return std::unexpected(make_error_code(runtime_errc::callback_failed));
    }
}

auto run_worker(std::stop_token token, loop_config config, loop_initializer& initialize,
                startup_promise& startup, completion_promise& completion) noexcept -> void {
    bool published = false;
    result<void> outcome;
    try {
        outcome = [&]() -> result<void> {
            // The loop, backend and registries all originate and die here,
            // on their owner. The initializer closure outlives the loop.
            auto created = event_loop::create(config);
            if (!created) {
                return std::unexpected(created.error());
            }
            auto loop = std::move(*created);
            auto sender = loop->sender();
            // Integrate jthread's cooperative token with the kernel wait.
            // The weak sender can safely be invoked even as the loop winds down.
            std::stop_callback wake_on_stop(token, [sender]() noexcept {
                // A stop callback cannot return an error. Explicit controller
                // request_stop reports the wake result separately.
                try {
                    (void)sender.request_stop();
                } catch (...) {
                    // No exception may escape a stop callback.
                }
            });

            auto initialized = initialize_loop(initialize, *loop);
            if (!initialized) {
                return initialized;
            }
            const auto state = loop->state();
            if (!state) {
                return std::unexpected(state.error());
            }
            if (*state != loop_state::ready) {
                return std::unexpected(make_error_code(runtime_errc::invalid_state));
            }
            startup.set_value(sender);
            published = true;
            return loop->run();
        }();
    } catch (const std::bad_alloc&) {
        outcome = std::unexpected(make_error_code(runtime_errc::allocation_failed));
    } catch (const std::system_error& error) {
        outcome = std::unexpected(error.code());
    } catch (...) {
        outcome = std::unexpected(make_error_code(runtime_errc::invalid_state));
    }

    // Each promise has exactly one publisher. Publication happens only after
    // all relevant initialization/teardown, including failed initialization.
    if (!published) {
        startup.set_value(std::unexpected(outcome ? make_error_code(runtime_errc::invalid_state)
                                                   : outcome.error()));
    }
    completion.set_value(outcome);
}

} // namespace

struct event_loop_thread::impl {
    const std::thread::id controller{std::this_thread::get_id()};
    submission_handle sender;
    std::future<result<void>> completion;
    std::optional<result<void>> joined_result;
    // Last member: its RAII stop/join happens BEFORE the other members die.
    std::jthread worker;
};

event_loop_thread::event_loop_thread(std::unique_ptr<impl> data) noexcept
    : data_(std::move(data)) {}

event_loop_thread::~event_loop_thread() noexcept {
    // Never detach or self-join. Destruction (like join) belongs to the
    // controller; transferring a live owner to another thread is unsupported.
    if (data_->worker.joinable() && std::this_thread::get_id() != data_->controller) {
        std::terminate();
    }
    // impl's jthread requests stop; wake_on_stop bridges it to eventfd.
}

auto event_loop_thread::start(
    loop_config config, loop_initializer initialize) -> result<std::unique_ptr<event_loop_thread>> {
    try {
        auto owner = std::unique_ptr<event_loop_thread>(
            new event_loop_thread(std::make_unique<impl>()));
        startup_promise startup;
        completion_promise completion;
        auto ready = startup.get_future();
        owner->data_->completion = completion.get_future();
        owner->data_->worker = std::jthread(
            [config, initialize = std::move(initialize), startup = std::move(startup),
             completion = std::move(completion)](std::stop_token token) mutable noexcept {
                run_worker(token, config, initialize, startup, completion);
            });

        // No handle escapes until the owner thread has created the loop and
        // completed setup. On startup error, local jthread RAII joins.
        auto started = ready.get();
        if (!started) {
            return std::unexpected(started.error());
        }
        owner->data_->sender = std::move(*started);
        return owner;
    } catch (const std::bad_alloc&) {
        return std::unexpected(make_error_code(runtime_errc::allocation_failed));
    } catch (const std::system_error& error) {
        return std::unexpected(error.code());
    } catch (const std::future_error& error) {
        return std::unexpected(error.code());
    }
}

auto event_loop_thread::sender() const noexcept -> submission_handle {
    return data_->sender;
}

auto event_loop_thread::request_stop() -> result<void> {
    if (std::this_thread::get_id() != data_->controller) {
        return std::unexpected(make_error_code(runtime_errc::wrong_thread));
    }
    // Return the explicit wake result. Also request the jthread token so its
    // normal stop callback participates (a repeated wake is harmless).
    auto requested = data_->sender.request_stop();
    (void)data_->worker.request_stop();
    return requested;
}

auto event_loop_thread::join() -> result<void> {
    if (std::this_thread::get_id() != data_->controller) {
        return std::unexpected(make_error_code(runtime_errc::wrong_thread));
    }
    if (data_->joined_result) {
        return *data_->joined_result;
    }
    try {
        if (data_->worker.joinable()) {
            data_->worker.join();
        }
        data_->joined_result = data_->completion.get();
    } catch (const std::system_error& error) {
        return std::unexpected(error.code());
    } catch (const std::future_error& error) {
        data_->joined_result = std::unexpected(error.code());
    }
    return *data_->joined_result;
}

} // namespace tinyevent
