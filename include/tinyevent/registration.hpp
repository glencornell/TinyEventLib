#pragma once

#include <tinyevent/result.hpp>

#include <compare>
#include <cstdint>
#include <memory>

namespace tinyevent {

struct registration_id {
    std::uint64_t value{0};

    constexpr auto operator<=>(const registration_id&) const noexcept = default;
    [[nodiscard]] explicit constexpr operator bool() const noexcept {
        return value != 0;
    }
};

namespace detail {
struct registration_state;
template<typename Payload>
class registration_registry;
}

// Scoped subscription. Moving transfers ownership; destruction requests
// cancellation. A handle does not keep its originating registry alive.
class [[nodiscard]] registration {
public:
    registration() noexcept = default;
    ~registration() noexcept;

    registration(const registration&) = delete;
    registration& operator=(const registration&) = delete;
    registration(registration&& other) noexcept;
    registration& operator=(registration&& other) noexcept;

    [[nodiscard]] registration_id id() const noexcept { return id_; }
    [[nodiscard]] bool active() const noexcept;

    // Live explicit cancellation is an owner-thread operation. Expired or
    // previously cancelled handles cancel successfully from any thread.
    [[nodiscard]] result<void> cancel() noexcept;

private:
    template<typename Payload>
    friend class detail::registration_registry;

    registration(registration_id id,
                 const std::shared_ptr<detail::registration_state>& state) noexcept;
    void abandon() noexcept;

    registration_id id_{};
    std::weak_ptr<detail::registration_state> state_;
};

} // namespace tinyevent
