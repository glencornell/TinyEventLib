#include <tinyevent/detail/linux/poll_backend.hpp>

#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <fcntl.h>
#include <iostream>
#include <limits>
#include <unistd.h>

namespace {

using namespace tinyevent;
using namespace std::chrono_literals;

auto check(bool condition, const char* message) -> void {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

enum class behavior { interrupt_then_ready, interrupt, error };
behavior mode = behavior::interrupt_then_ready;
int calls = 0;
int observed_timeout = 0;

auto injected_poll(pollfd* descriptors, nfds_t count, int timeout) -> int {
    ++calls;
    observed_timeout = timeout;
    if (mode == behavior::error) {
        errno = EIO;
        return -1;
    }
    if (mode == behavior::interrupt || calls == 1) {
        errno = EINTR;
        return -1;
    }
    check(count == 1 && descriptors[0].events == (POLLIN | POLLPRI), "native mask");
    descriptors[0].revents = POLLIN | POLLPRI | POLLERR | POLLHUP | POLLNVAL;
    return 1;
}

} // namespace

auto main() -> int {
    using clock = std::chrono::steady_clock;
    using tinyevent::detail::wait_timeout_ms;
    const auto epoch = clock::time_point{};
    check(wait_timeout_ms({}, epoch) == -1, "no deadline");
    check(wait_timeout_ms(epoch, epoch) == 0, "expired deadline");
    check(wait_timeout_ms(epoch + 1ns, epoch) == 1, "ceil sub-ms timeout");
    check(wait_timeout_ms(epoch + 3ms, epoch) == 3, "exact ms timeout");
    check(wait_timeout_ms(clock::time_point::max(), clock::time_point::min()) ==
          std::numeric_limits<int>::max(), "saturate distant deadline without overflow");

    auto backend = detail::make_poll_backend(&injected_poll);
    check(backend.has_value(), "injected backend");
    int fds[2]{};
    check(::pipe2(fds, O_CLOEXEC | O_NONBLOCK) == 0, "pipe2");
    auto reader = unique_fd::adopt(fds[0]);
    auto writer = unique_fd::adopt(fds[1]);
    check(reader && writer, "own test pipe");
    const registration_id id{42};
    check((*backend)->add(id, reader->borrow(), io_events::readable | io_events::priority).has_value(),
          "register injected watcher");
    const auto expected = io_events::readable | io_events::priority | io_events::error |
                          io_events::hangup | io_events::invalid;
    auto ready = (*backend)->wait({});
    check(ready && ready->size() == 1 && ready->front().id == id &&
          ready->front().events == expected && calls == 2 && observed_timeout == -1,
          "EINTR retried, complete ready mask preserved");

    mode = behavior::interrupt;
    calls = 0;
    auto expired = (*backend)->wait(clock::time_point::min());
    check(expired && expired->empty() && calls == 1 && observed_timeout == 0,
          "expired interrupted wait returns without spinning");

    mode = behavior::error;
    auto failed = (*backend)->wait({});
    check(!failed && failed.error() == system_error_from_errno(EIO), "preserve errno");
    check((*backend)->retire(id).has_value() && (*backend)->retire(id).has_value(),
          "idempotent backend retire");
    (*backend)->shutdown();
    auto stopped = (*backend)->wait(epoch);
    check(!stopped && stopped.error() == runtime_errc::stopped, "closed backend");
}
