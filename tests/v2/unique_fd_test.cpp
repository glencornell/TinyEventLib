#include <tinyevent/linux/unique_fd.hpp>

#include <array>
#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <iostream>
#include <system_error>
#include <type_traits>
#include <unistd.h>
#include <utility>

namespace {

auto check(bool condition, const char* message) -> void {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

auto is_closed(int fd) -> bool {
    const int flags = ::fcntl(fd, F_GETFD);
    return flags == -1 && errno == EBADF;
}

} // namespace

auto main() -> int {
    using tinyevent::borrowed_fd;
    using tinyevent::unique_fd;
    using tinyevent::runtime_errc;

    static_assert(!std::is_copy_constructible_v<unique_fd>);
    static_assert(!std::is_copy_assignable_v<unique_fd>);
    static_assert(std::is_nothrow_move_constructible_v<unique_fd>);
    static_assert(std::is_nothrow_move_assignable_v<unique_fd>);
    static_assert(std::is_nothrow_destructible_v<unique_fd>);
    static_assert(std::is_copy_constructible_v<borrowed_fd>);

    unique_fd empty;
    check(!empty && !empty.borrow(), "empty descriptor");
    check(empty.reset().has_value(), "empty reset");
    check(empty.release() == -1, "empty release");
    auto bad = unique_fd::adopt(-1);
    check(!bad && bad.error() == runtime_errc::invalid_argument, "negative adoption");

    std::array<int, 2> pipe{};
    check(::pipe2(pipe.data(), O_NONBLOCK | O_CLOEXEC) == 0, "pipe2");
    const int read_fd = pipe[0];
    const int write_fd = pipe[1];

    {
        auto read_result = unique_fd::adopt(read_fd);
        auto write_result = unique_fd::adopt(write_fd);
        check(read_result.has_value() && write_result.has_value(), "adoption");
        unique_fd reader = std::move(*read_result);
        unique_fd writer = std::move(*write_result);
        check(!*read_result && !*write_result, "moved result owners");

        {
            const borrowed_fd borrowed = reader.borrow();
            check(borrowed.native_handle() == read_fd, "borrowed number");
            const int descriptor_flags = ::fcntl(borrowed.native_handle(), F_GETFD);
            const int status_flags = ::fcntl(borrowed.native_handle(), F_GETFL);
            check(descriptor_flags != -1 && (descriptor_flags & FD_CLOEXEC) != 0,
                  "close-on-exec flag preserved");
            check(status_flags != -1 && (status_flags & O_NONBLOCK) != 0,
                  "nonblocking flag preserved");
        }
        check(!is_closed(read_fd), "borrower must not close descriptor");

        const int released = reader.release();
        check(released == read_fd && !reader && !is_closed(read_fd), "release");
        auto adopted_again = unique_fd::adopt(released);
        check(adopted_again.has_value(), "readoption");
        reader = std::move(*adopted_again);

        writer = std::move(reader);
        check(!reader && writer.native_handle() == read_fd, "move assignment");
        check(is_closed(write_fd), "old owned descriptor closed");
        check(!is_closed(read_fd), "new owned descriptor preserved");
    }
    check(is_closed(read_fd), "scope cleanup");
    auto closed = unique_fd::adopt(read_fd);
    check(!closed && closed.error() == std::errc::bad_file_descriptor,
          "closed descriptor error");

    check(::pipe2(pipe.data(), O_NONBLOCK | O_CLOEXEC) == 0, "second pipe2");
    auto owner = unique_fd::adopt(pipe[0]);
    check(owner.has_value(), "second adoption");
    check(owner->reset().has_value() && !*owner, "explicit reset");
    check(is_closed(pipe[0]), "reset actually closes");
    check(owner->reset().has_value(), "repeated reset");
    check(::close(pipe[1]) == 0, "test cleanup");

    return EXIT_SUCCESS;
}
