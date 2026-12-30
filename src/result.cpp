#include <tinyevent/result.hpp>

#include <string>

namespace tinyevent {
namespace {

class runtime_category final : public std::error_category {
public:
    [[nodiscard]] auto name() const noexcept -> const char* override {
        return "tinyevent";
    }

    [[nodiscard]] auto message(int value) const -> std::string override {
        switch (static_cast<runtime_errc>(value)) {
        case runtime_errc::invalid_argument: return "invalid argument";
        case runtime_errc::invalid_registration: return "invalid registration";
        case runtime_errc::capacity_exhausted: return "capacity exhausted";
        case runtime_errc::stopping: return "runtime is stopping";
        case runtime_errc::stopped: return "runtime is stopped";
        case runtime_errc::unsupported_operation: return "unsupported operation";
        case runtime_errc::wrong_thread: return "operation requires the owner thread";
        case runtime_errc::reentrant_dispatch: return "nested dispatch is not permitted";
        case runtime_errc::callback_failed: return "callback failed";
        case runtime_errc::allocation_failed: return "allocation failed";
        case runtime_errc::invalid_state: return "invalid runtime state";
        case runtime_errc::deadline_overflow: return "timer deadline out of range";
        }
        return "unknown tinyevent error";
    }
};

} // namespace

auto runtime_error_category() noexcept -> const std::error_category& {
    static const runtime_category category;
    return category;
}

auto make_error_code(runtime_errc error) noexcept -> std::error_code {
    return {static_cast<int>(error), runtime_error_category()};
}

} // namespace tinyevent
