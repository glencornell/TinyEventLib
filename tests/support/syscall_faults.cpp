// GNU-compatible link-time --wrap hooks. These symbols exist only in the
// static-library fault test executable. Calls not selected by a one-shot
// plan are forwarded to the real Linux syscall/libc entry point.
#include "syscall_faults.hpp"

#include <array>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <fcntl.h>
#include <pthread.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/signalfd.h>
#include <unistd.h>

extern "C" {
int __real_fcntl(int, int, ...);
int __real_close(int);
int __real_eventfd(unsigned int, int);
int __real_epoll_create1(int);
int __real_epoll_ctl(int, int, int, epoll_event*);
int __real_signalfd(int, const sigset_t*, int);
int __real_pthread_sigmask(int, const sigset_t*, sigset_t*);
ssize_t __real_read(int, void*, size_t);
ssize_t __real_write(int, const void*, size_t);
}

namespace tinyevent::test::fault {
namespace {
struct plan {
    call operation{call::none};
    int error{};
    int fd{any_value};
    int command{any_value};
    effect behavior{effect::fail};
    bool used{false};
    int calls{};
};
thread_local plan current;
thread_local int last_event{-1}, last_epoll{-1}, last_signal{-1};
thread_local std::array<int, 64> closed{};
thread_local std::size_t close_count{};

bool hit(call operation, int fd = any_value, int command = any_value) noexcept {
    if (current.operation != operation ||
        (current.fd != any_value && current.fd != fd) ||
        (current.command != any_value && current.command != command)) {
        return false;
    }
    ++current.calls;
    if (current.used) {
        return false;
    }
    current.used = true;
    return true;
}

int fail() noexcept {
    errno = current.error;
    return -1;
}
} // namespace

void arm(call operation, int error, int fd, int command, effect behavior) noexcept {
    current = {operation, error, fd, command, behavior, false, 0};
}
bool fired() noexcept { return current.used; }
int matches() noexcept { return current.calls; }
void clear() noexcept { current = {}; }
int event_fd() noexcept { return last_event; }
int epoll_fd() noexcept { return last_epoll; }
int signal_fd() noexcept { return last_signal; }
bool is_open(int fd) noexcept { return fd >= 0 && __real_fcntl(fd, F_GETFD) != -1; }
void reset_observations() noexcept {
    last_event = last_epoll = last_signal = -1;
    close_count = 0;
}
bool closed_before(int first, int second) noexcept {
    bool seen_first = false;
    for (std::size_t i = 0; i < close_count; ++i) {
        if (closed[i] == second) {
            return seen_first;
        }
        if (closed[i] == first) {
            seen_first = true;
        }
    }
    return false;
}

extern "C" int __wrap_fcntl(int fd, int command, ...) {
    if (hit(call::fcntl, fd, command)) { return fail(); }
    // This executable and the runtime use only argumentless GETFD/GETFL.
    // Fail explicitly on unexpected commands rather than reading a variadic
    // argument with an incorrect type.
    if (command != F_GETFD && command != F_GETFL) {
        errno = EINVAL;
        return -1;
    }
    return __real_fcntl(fd, command);
}
extern "C" int __wrap_close(int fd) {
    if (close_count < closed.size()) { closed[close_count++] = fd; }
    if (hit(call::close, fd)) {
        // Linux close releases the descriptor even when EINTR is returned.
        (void)__real_close(fd);
        return fail();
    }
    return __real_close(fd);
}
extern "C" int __wrap_eventfd(unsigned int value, int flags) {
    if (hit(call::eventfd)) { return fail(); }
    last_event = __real_eventfd(value, flags);
    return last_event;
}
extern "C" int __wrap_epoll_create1(int flags) {
    if (hit(call::epoll_create1)) { return fail(); }
    last_epoll = __real_epoll_create1(flags);
    return last_epoll;
}
extern "C" int __wrap_epoll_ctl(int epoll, int command, int fd, epoll_event* event) {
    if (hit(call::epoll_ctl, fd, command)) { return fail(); }
    return __real_epoll_ctl(epoll, command, fd, event);
}
extern "C" int __wrap_signalfd(int fd, const sigset_t* mask, int flags) {
    if (hit(call::signalfd)) { return fail(); }
    last_signal = __real_signalfd(fd, mask, flags);
    return last_signal;
}
extern "C" int __wrap_pthread_sigmask(int how, const sigset_t* set, sigset_t* old) {
    if (set && hit(call::pthread_sigmask, any_value, how)) {
        return current.error; // pthread API returns the error, not errno.
    }
    return __real_pthread_sigmask(how, set, old);
}
extern "C" ssize_t __wrap_read(int fd, void* buffer, size_t size) {
    if (hit(call::read, fd)) {
        if (current.behavior == effect::short_transfer ||
            current.behavior == effect::consume_then_fail) {
            // Consume the real record/counter first; tests never leave a
            // pending managed signal behind when restoring its original mask.
            const auto bytes = __real_read(fd, buffer, size);
            if (bytes < 0) { return bytes; }
            if (current.behavior == effect::short_transfer) { return 1; }
        }
        return fail();
    }
    return __real_read(fd, buffer, size);
}
extern "C" ssize_t __wrap_write(int fd, const void* buffer, size_t size) {
    if (hit(call::write, fd)) {
        if (current.behavior == effect::short_transfer) { return 1; }
        if (current.behavior == effect::ready_then_eagain) {
            // EAGAIN on eventfd write means a wake is already pending.
            const auto bytes = __real_write(fd, buffer, size);
            if (bytes < 0) { return bytes; }
        }
        return fail();
    }
    return __real_write(fd, buffer, size);
}
} // namespace tinyevent::test::fault
