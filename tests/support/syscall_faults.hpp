#pragma once

#include <cstddef>

namespace tinyevent::test::fault {

// Test-only, thread-local one-shot fault plan. No production interception.
enum class call { none, fcntl, close, eventfd, epoll_create1, epoll_ctl, signalfd,
                  pthread_sigmask, read, write };
enum class effect { fail, short_transfer, consume_then_fail, ready_then_eagain };
inline constexpr int any_value = -1;

auto arm(call operation, int error, int fd = any_value, int command = any_value,
         effect behavior = effect::fail) noexcept -> void;
[[nodiscard]] auto fired() noexcept -> bool;
[[nodiscard]] auto matches() noexcept -> int;
auto clear() noexcept -> void;

// Last real private descriptor allocated by each syscall on this test thread.
[[nodiscard]] auto event_fd() noexcept -> int;
[[nodiscard]] auto epoll_fd() noexcept -> int;
[[nodiscard]] auto signal_fd() noexcept -> int;
[[nodiscard]] auto is_open(int fd) noexcept -> bool;
auto reset_observations() noexcept -> void;
[[nodiscard]] auto closed_before(int first, int second) noexcept -> bool;

} // namespace tinyevent::test::fault
