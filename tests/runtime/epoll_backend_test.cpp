#include <tinyevent/detail/linux/epoll_backend.hpp>

#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <iostream>
#include <unistd.h>

namespace {
using namespace tinyevent;

auto check(bool condition, const char* message) -> void {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

enum class behavior { interrupt_then_real, interrupt, error };
behavior mode = behavior::interrupt_then_real;
int calls = 0;
auto injected_wait(int fd, epoll_event* events, int count, int timeout) -> int {
    ++calls;
    if (mode == behavior::error) {
        errno = EIO;
        return -1;
    }
    if (mode == behavior::interrupt || calls == 1) {
        errno = EINTR;
        return -1;
    }
    return ::epoll_wait(fd, events, count, timeout);
}
} // namespace

auto main() -> int {
    auto backend = detail::make_epoll_backend(&injected_wait);
    check(backend.has_value(), "epoll create");
    int fds[2]{};
    check(::pipe2(fds, O_CLOEXEC | O_NONBLOCK) == 0, "pipe");
    auto reader = unique_fd::adopt(fds[0]);
    auto writer = unique_fd::adopt(fds[1]);
    check(reader && writer, "adopt");
    const registration_id id{43};
    check((*backend)->add(id, reader->borrow(), io_events::readable).has_value(), "add");
    check(::write(writer->native_handle(), "a", 1) == 1, "write");
    auto ready = (*backend)->wait({});
    check(ready && ready->size() == 1 && ready->front().id == id &&
          ready->front().events == io_events::readable && calls == 2, "EINTR retry");
    calls = 0;
    mode = behavior::interrupt;
    auto expired = (*backend)->wait(std::chrono::steady_clock::time_point::min());
    check(expired && expired->empty() && calls == 1, "expired EINTR yields");
    mode = behavior::error;
    auto error = (*backend)->wait({});
    check(!error && error.error() == system_error_from_errno(EIO), "errno preserved");
    check((*backend)->retire(id).has_value() && (*backend)->retire(id).has_value(), "retirement");
    check(reader->reset().has_value(), "close after retirement");
    (*backend)->shutdown();
    auto stopped = (*backend)->wait({});
    check(!stopped && stopped.error() == runtime_errc::stopped, "terminal shutdown");
}
