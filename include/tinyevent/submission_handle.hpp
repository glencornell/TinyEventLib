#pragma once

#include <tinyevent/result.hpp>
#include <tinyevent/task.hpp>

#include <memory>

namespace tinyevent {

class event_loop;
namespace detail { class submission_state; }

// Copyable, thread-safe producer capability. It does not keep the loop or
// its kernel descriptors alive. Use copies across threads; never mutate a
// handle object concurrently with accessing that same object.
class submission_handle {
public:
    submission_handle() noexcept = default;
    [[nodiscard]] auto post(task work) const -> result<void>;
    [[nodiscard]] auto request_stop() const -> result<void>;

private:
    friend class event_loop;
    explicit submission_handle(const std::shared_ptr<detail::submission_state>& state) noexcept
        : state_(state) {}

    std::weak_ptr<detail::submission_state> state_;
};

} // namespace tinyevent
