#pragma once

#include <tinyevent/event_loop.hpp>

#include <functional>
#include <memory>

namespace tinyevent {

// Runs once on the event loop's owner before publishing the producer handle.
// Keep any owned resources/registrations in the initializer's captures or
// other appropriately scoped state. Do not start dispatch from this callback.
using loop_initializer = std::move_only_function<result<void>(event_loop&)>;

// Optional structured owner of exactly one event loop and one std::jthread.
// The starting thread controls request_stop/join/destruction. Publish copies
// of sender() to producers; never expose the worker's event_loop reference.
class event_loop_thread final {
public:
    [[nodiscard]] static auto start(
        loop_config config = {}, loop_initializer initialize = {})
        -> result<std::unique_ptr<event_loop_thread>>;
    ~event_loop_thread() noexcept;

    event_loop_thread(const event_loop_thread&) = delete;
    auto operator=(const event_loop_thread&) -> event_loop_thread& = delete;
    event_loop_thread(event_loop_thread&&) = delete;
    auto operator=(event_loop_thread&&) -> event_loop_thread& = delete;

    [[nodiscard]] auto sender() const noexcept -> submission_handle;

    // Terminal cooperative stop. Only the starting/controller thread may
    // call this member; worker/producer threads use sender().request_stop().
    [[nodiscard]] auto request_stop() -> result<void>;

    // Waits for completion and returns the worker's run result. Does not
    // implicitly request stop. Repeated joins return the same result.
    [[nodiscard]] auto join() -> result<void>;

private:
    struct impl;
    explicit event_loop_thread(std::unique_ptr<impl> data) noexcept;
    std::unique_ptr<impl> data_;
};

} // namespace tinyevent
