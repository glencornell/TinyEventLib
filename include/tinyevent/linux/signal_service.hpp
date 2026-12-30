#pragma once

#include <tinyevent/event_loop.hpp>

#include <cstddef>
#include <functional>
#include <memory>
#include <span>

namespace tinyevent {

using signal_callback = std::move_only_function<void(int)>;

struct signal_config {
    std::size_t subscription_capacity{64};
    std::size_t signals_per_turn{16};
};

// One process-wide coordinator. Create on the loop's owner before creating
// worker threads, retain until workers join, then close on that same owner.
// The referenced event_loop must outlive this service.
class signal_service final {
public:
    [[nodiscard]] static auto create(
        event_loop& loop, std::span<const int> managed, signal_config config = {})
        -> result<std::unique_ptr<signal_service>>;
    ~signal_service() noexcept;

    signal_service(const signal_service&) = delete;
    auto operator=(const signal_service&) -> signal_service& = delete;
    signal_service(signal_service&&) = delete;
    auto operator=(signal_service&&) -> signal_service& = delete;

    [[nodiscard]] auto subscribe(int signal, signal_callback callback) -> result<registration>;

    // Stop/join workers and leave dispatch before close. Restores the exact
    // coordinating thread mask; pending signals retain normal POSIX semantics.
    [[nodiscard]] auto close() -> result<void>;

private:
    struct impl;
    explicit signal_service(std::unique_ptr<impl> data) noexcept;
    std::unique_ptr<impl> data_;
};

} // namespace tinyevent
