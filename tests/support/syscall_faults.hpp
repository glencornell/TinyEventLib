#pragma once

#include <cstddef>

namespace tinyevent::test::fault {

// Test-only, thread-local one-shot fault plan. No production interception.
enum class call { none, fcntl, close, eventfd, epoll_create1, epoll_ctl, signalfd,
                  pthread_sigmask, read, write };
enum class effect { fail, short_transfer, consume_then_fail, ready_then_eagain };
inline constexpr int any_value = -1;

void arm(call operation, int error, int fd = any_value, int command = any_value,
         effect behavior = effect::fail) noexcept;
[[nodiscard]] bool fired() noexcept;
[[nodiscard]] int matches() noexcept;
void clear() noexcept;

// Last real private descriptor allocated by each syscall on this test thread.
[[nodiscard]] int event_fd() noexcept;
[[nodiscard]] int epoll_fd() noexcept;
[[nodiscard]] int signal_fd() noexcept;
[[nodiscard]] bool is_open(int fd) noexcept;
void reset_observations() noexcept;
[[nodiscard]] bool closed_before(int first, int second) noexcept;

} // namespace tinyevent::test::fault
