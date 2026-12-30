#include <tinyevent/linux/unique_fd.hpp>

#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#include <utility>

namespace tinyevent {

unique_fd::~unique_fd() noexcept {
    // Destructors cannot report close errors. Call reset() explicitly when
    // the caller needs the close result.
    (void)reset();
}

unique_fd::unique_fd(unique_fd&& other) noexcept
    : fd_(other.release()) {}

auto unique_fd::operator=(unique_fd&& other) noexcept -> unique_fd& {
    if (this != &other) {
        (void)reset();
        fd_ = other.release();
    }
    return *this;
}

auto unique_fd::adopt(int fd) noexcept -> result<unique_fd> {
    if (fd < 0) {
        return std::unexpected(make_error_code(runtime_errc::invalid_argument));
    }
    // Verify it is open without changing status/descriptor flags. The caller
    // must already possess exclusive ownership; this cannot detect aliases.
    int flags;
    do {
        flags = ::fcntl(fd, F_GETFD);
    } while (flags == -1 && errno == EINTR);
    if (flags == -1) {
        const int error = errno;
        return std::unexpected(system_error_from_errno(error));
    }
    return unique_fd(fd);
}

auto unique_fd::release() noexcept -> int {
    return std::exchange(fd_, -1);
}

auto unique_fd::reset() noexcept -> result<void> {
    const int fd = release();
    if (fd < 0) {
        return {};
    }

    // On Linux close releases the descriptor even when interrupted (except
    // EBADF, meaning it was not open); retrying can close a reused descriptor.
    if (::close(fd) == -1) {
        const int error = errno;
        return std::unexpected(system_error_from_errno(error));
    }
    return {};
}

} // namespace tinyevent
