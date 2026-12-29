#pragma once

#include <tinyevent/result.hpp>

namespace tinyevent {

// A copyable descriptor number, not a lifetime guarantee or an owner.
class borrowed_fd {
public:
    constexpr borrowed_fd() noexcept = default;
    explicit constexpr borrowed_fd(int fd) noexcept : fd_(fd >= 0 ? fd : -1) {}

    [[nodiscard]] constexpr int native_handle() const noexcept { return fd_; }
    [[nodiscard]] constexpr bool valid() const noexcept { return fd_ >= 0; }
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
    unique_fd& operator=(const unique_fd&) = delete;
    unique_fd(unique_fd&& other) noexcept;
    unique_fd& operator=(unique_fd&& other) noexcept;

    // On failure ownership stays with the caller. Does not alter fd flags.
    [[nodiscard]] static result<unique_fd> adopt(int fd) noexcept;

    [[nodiscard]] int native_handle() const noexcept { return fd_; }
    [[nodiscard]] bool valid() const noexcept { return fd_ >= 0; }
    [[nodiscard]] explicit operator bool() const noexcept { return valid(); }
    [[nodiscard]] borrowed_fd borrow() const noexcept { return borrowed_fd{fd_}; }

    // Transfers ownership to the caller, leaving this object empty.
    [[nodiscard]] int release() noexcept;

    // Closes the descriptor and leaves this object empty even on close error.
    // An empty owner resets successfully.
    [[nodiscard]] result<void> reset() noexcept;

private:
    explicit unique_fd(int fd) noexcept : fd_(fd) {}

    int fd_{-1};
};

} // namespace tinyevent
