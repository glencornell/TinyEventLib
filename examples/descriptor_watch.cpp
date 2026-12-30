#include <tinyevent/event_loop.hpp>
#include <tinyevent/linux/unique_fd.hpp>
#include <tinyevent/tv.hpp>

#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <iostream>
#include <string_view>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace {
auto run(tv::backend_kind backend) -> tv::result<void> {
    int fds[2]{};
    if (::pipe2(fds, O_NONBLOCK | O_CLOEXEC) == -1) {
        return std::unexpected(tv::system_error_from_errno(errno));
    }
    auto reader = tv::unique_fd::adopt(fds[0]);
    if (!reader) {
        // Failed adoption does not transfer ownership.
        (void)::close(fds[0]);
        (void)::close(fds[1]);
        return std::unexpected(reader.error());
    }
    auto writer = tv::unique_fd::adopt(fds[1]);
    if (!writer) {
        (void)::close(fds[1]);
        return std::unexpected(writer.error());
    }

    char received = '\0';
    tv::result<void> read_result;
    // Descriptor owners and callback state outlive the loop.
    auto created = tv::event_loop::create({.backend = backend});
    if (!created) {
        return std::unexpected(created.error());
    }
    auto loop = std::move(*created);
    auto watch = loop->watch(reader->borrow(), tv::io_events::readable,
        [&](tv::io_events events) {
            if (tv::any(events & (tv::io_events::error | tv::io_events::hangup |
                                  tv::io_events::invalid))) {
                read_result = std::unexpected(std::make_error_code(std::errc::io_error));
                return;
            }
            if (tv::any(events & tv::io_events::readable)) {
                ssize_t count;
                do {
                    count = ::read(reader->native_handle(), &received, 1);
                } while (count == -1 && errno == EINTR);
                if (count == -1) {
                    read_result = std::unexpected(tv::system_error_from_errno(errno));
                } else if (count != 1) {
                    read_result = std::unexpected(std::make_error_code(std::errc::io_error));
                }
            }
        });
    if (!watch) {
        return std::unexpected(watch.error());
    }

    const char sent = 'A';
    ssize_t count;
    do {
        count = ::write(writer->native_handle(), &sent, 1);
    } while (count == -1 && errno == EINTR);
    if (count == -1) {
        return std::unexpected(tv::system_error_from_errno(errno));
    }
    if (count != 1) {
        return std::unexpected(std::make_error_code(std::errc::io_error));
    }

    // The pipe is already readable; one nonblocking dispatch turn suffices.
    if (auto dispatched = loop->run_once(); !dispatched) {
        return dispatched;
    }
    // Synchronously detach the kernel interest before either fd can close.
    if (auto detached = loop->unwatch(*watch); !detached) {
        return detached;
    }
    if (auto stopped = loop->stop(); !stopped) {
        return stopped;
    }
    if (!read_result) {
        return read_result;
    }
    if (received != sent) {
        return std::unexpected(tv::make_error_code(tv::runtime_errc::invalid_state));
    }
    std::cout << "Received: " << received << '\n';
    return {};
}
} // namespace

auto main(int argc, char** argv) -> int {
    const auto name = argc > 1 ? std::string_view{argv[1]} : "poll";
    if (argc > 2 || (name != "poll" && name != "epoll")) {
        std::cerr << "Usage: tinyevent_descriptor_watch [poll|epoll]\n";
        return EXIT_FAILURE;
    }
    if (auto result = run(name == "poll" ? tv::backend_kind::poll : tv::backend_kind::epoll);
        !result) {
        std::cerr << result.error().message() << '\n';
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
