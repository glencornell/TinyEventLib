#pragma once

#include <tinyevent/result.hpp>

namespace tinyevent {

// A copyable descriptor number, not a lifetime guarantee or an owner.
class borrowed_fd {
public:
    constexpr borrowed_fd() noexcept = default;
    explicit constexpr borrowed_fd(int fd) noexcept : fd_(fd >= 0 ? fd : -1) {}

    [[nodiscard]] constexpr auto native_handle() const noexcept -> int { return fd_; }
    [[nodiscard]] constexpr auto valid() const noexcept -> bool { return fd_ >= 0; }
    [[nodiscard]] explicit constexpr operator bool() const noexcept { return valid(); }

private:
    int fd_{-1};
};

// Owns one open Linux descriptor. The caller must transfer exclusive
// ownership; two owners of the same descriptor are not permitted.
class [[nodiscard]] unique_fd {
public:
    unique_fd() noexcept = default;
    ~unique_fd() noexcept;

    unique_fd(const unique_fd&) = delete;
    auto operator=(const unique_fd&) -> unique_fd& = delete;
    unique_fd(unique_fd&& other) noexcept;
    auto operator=(unique_fd&& other) noexcept -> unique_fd&;

    // On failure ownership stays with the caller. Does not alter fd flags.
    [[nodiscard]] static auto adopt(int fd) noexcept -> result<unique_fd>;

    [[nodiscard]] auto native_handle() const noexcept -> int { return fd_; }
    [[nodiscard]] auto valid() const noexcept -> bool { return fd_ >= 0; }
    [[nodiscard]] explicit operator bool() const noexcept { return valid(); }
    [[nodiscard]] auto borrow() const noexcept -> borrowed_fd { return borrowed_fd{fd_}; }

    // Transfers ownership to the caller, leaving this object empty.
    [[nodiscard]] auto release() noexcept -> int;

    // Closes the descriptor and leaves this object empty even on close error.
    // An empty owner resets successfully.
    [[nodiscard]] auto reset() noexcept -> result<void>;

private:
    explicit unique_fd(int fd) noexcept : fd_(fd) {}

    int fd_{-1};
};

} // namespace tinyevent
