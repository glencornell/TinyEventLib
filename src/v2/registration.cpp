#include <tinyevent/registration.hpp>
#include <tinyevent/detail/registration_state.hpp>

#include <thread>
#include <utility>

namespace tinyevent {

registration::registration(
    registration_id id, const std::shared_ptr<detail::registration_state>& state) noexcept
    : id_(id), state_(state) {}

registration::~registration() noexcept {
    abandon();
}

registration::registration(registration&& other) noexcept
    : id_(std::exchange(other.id_, {})), state_(std::move(other.state_)) {}

registration& registration::operator=(registration&& other) noexcept {
    if (this != &other) {
        abandon();
        id_ = std::exchange(other.id_, {});
        state_ = std::move(other.state_);
    }
    return *this;
}

bool registration::active() const noexcept {
    if (const auto state = state_.lock()) {
        return state->live();
    }
    return false;
}

result<void> registration::cancel() noexcept {
    const auto state = state_.lock();
    if (!state || !state->live()) {
        return {};
    }
    if (std::this_thread::get_id() != state->owner) {
        return std::unexpected(make_error_code(runtime_errc::wrong_thread));
    }
    state->cancel();
    return {};
}

void registration::abandon() noexcept {
    if (const auto state = state_.lock()) {
        // May happen on another thread; only the atomic logical cancellation
        // marker changes. Physical retirement stays on the owner thread.
        state->cancel();
    }
    state_.reset();
    id_ = {};
}

} // namespace tinyevent
