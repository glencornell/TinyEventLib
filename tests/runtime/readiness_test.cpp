#include <tinyevent/event_loop.hpp>

#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <iostream>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>

namespace {

using namespace tinyevent;

auto check(bool condition, const char* message) -> void {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

auto adopt(int fd) -> unique_fd {
    auto owned = unique_fd::adopt(fd);
    check(owned.has_value(), "adopt test descriptor");
    return std::move(*owned);
}

auto make_pipe() -> std::pair<unique_fd, unique_fd> {
    int fds[2]{};
    check(::pipe2(fds, O_NONBLOCK | O_CLOEXEC) == 0, "pipe2");
    return {adopt(fds[0]), adopt(fds[1])};
}

auto make_socket_pair() -> std::pair<unique_fd, unique_fd> {
    int fds[2]{};
    check(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, fds) == 0,
          "socketpair");
    return {adopt(fds[0]), adopt(fds[1])};
}

auto make_tcp_pair() -> std::pair<unique_fd, unique_fd> {
    auto listener = adopt(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    check(::bind(listener.native_handle(), reinterpret_cast<sockaddr*>(&address),
                 sizeof(address)) == 0 && ::listen(listener.native_handle(), 1) == 0,
          "loopback listener");
    socklen_t length = sizeof(address);
    check(::getsockname(listener.native_handle(), reinterpret_cast<sockaddr*>(&address),
                        &length) == 0, "bound address");
    auto sender = adopt(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
    check(::connect(sender.native_handle(), reinterpret_cast<const sockaddr*>(&address),
                    length) == 0, "connect loopback");
    auto receiver = adopt(::accept4(listener.native_handle(), nullptr, nullptr,
                                    SOCK_CLOEXEC | SOCK_NONBLOCK));
    return {std::move(receiver), std::move(sender)};
}

auto make_loop(loop_config config = {}) -> std::unique_ptr<event_loop> {
    auto created = event_loop::create(config);
    check(created.has_value(), "create loop");
    return std::move(*created);
}

auto conformance(backend_kind kind) -> void {
    auto [reader, writer] = make_pipe();
    const int before_flags = ::fcntl(reader.native_handle(), F_GETFL);
    const int before_fdflags = ::fcntl(reader.native_handle(), F_GETFD);
    auto loop = make_loop({.backend = kind});
    auto other = make_loop({.backend = kind});

    auto invalid = loop->watch({}, io_events::readable, [](io_events) {});
    check(!invalid && invalid.error() == runtime_errc::invalid_argument, "invalid fd");
    auto invalid_interest = loop->watch(reader.borrow(), io_events::error, [](io_events) {});
    check(!invalid_interest && invalid_interest.error() == runtime_errc::invalid_argument,
          "output-only interest rejected");
    auto empty_callback = loop->watch(reader.borrow(), io_events::readable, {});
    check(!empty_callback && empty_callback.error() == runtime_errc::invalid_argument,
          "empty I/O callback rejected");

    int received = 0;
    auto watched = loop->watch(reader.borrow(), io_events::readable, [&](io_events events) {
        check(any(events & io_events::readable), "readable pipe");
        char byte{};
        check(::read(reader.native_handle(), &byte, 1) == 1 && byte == 'x', "pipe payload");
        ++received;
        check(loop->stop().has_value(), "stop from readable callback");
    });
    check(watched.has_value(), "watch pipe");
    auto foreign = other->watch(reader.borrow(), io_events::readable, [](io_events) {});
    check(foreign.has_value() && foreign->id() == watched->id(), "colliding registry-local ID");
    auto cross_loop = loop->update_watch(*foreign, io_events::writable);
    check(!cross_loop && cross_loop.error() == runtime_errc::invalid_registration,
          "foreign registration rejected");
    check(other->stop().has_value(), "stop other loop");

    check(::fcntl(reader.native_handle(), F_GETFL) == before_flags &&
          ::fcntl(reader.native_handle(), F_GETFD) == before_fdflags, "watch does not change flags");
    check(loop->run_once().has_value() && received == 0, "empty nonblocking pipe");
    check(::write(writer.native_handle(), "x", 1) == 1, "write payload");
    check(loop->run().has_value() && received == 1 && !watched->active(), "blocking run delivers");
    check(::fcntl(reader.native_handle(), F_GETFD) == before_fdflags, "stop does not close borrow");

    auto [left, right] = make_socket_pair();
    auto duplicate = make_loop({.readiness_per_turn = 1, .backend = kind});
    int reads = 0;
    int writes = 0;
    const auto interest = io_events::readable;
    auto read_watch = duplicate->watch(left.borrow(), interest, [&](io_events events) {
        check(events == io_events::readable, "independent read mask");
        ++reads;
    });
    auto write_watch = duplicate->watch(left.borrow(), io_events::writable, [&](io_events events) {
        check(events == io_events::writable, "independent write mask");
        ++writes;
    });
    check(read_watch && write_watch, "duplicate fd subscriptions");
    check(::write(right.native_handle(), "z", 1) == 1, "socket payload");
    check(duplicate->run_once().has_value() && reads == 1 && writes == 0,
          "first snapshot bounded");
    const auto original_id = write_watch->id();
    check(duplicate->update_watch(*write_watch, io_events::none).has_value() &&
          write_watch->id() == original_id, "interest update preserves identity");
    check(duplicate->run_once().has_value() && writes == 0,
          "old buffered write notification discarded");
    check(duplicate->run_once().has_value() && reads == 2 && writes == 0,
          "level-triggered unread data");
    check(read_watch->cancel().has_value(), "cancel read watch");
    auto stale = duplicate->update_watch(*read_watch, io_events::readable);
    check(!stale && stale.error() == runtime_errc::invalid_registration, "cancelled watch rejected");
    check(duplicate->update_watch(*write_watch, io_events::writable).has_value(),
          "restore write interest");
    check(duplicate->run_once().has_value() && writes == 1, "restored writable interest");
    check(duplicate->unwatch(*write_watch).has_value(), "synchronous unwatch");
    check(duplicate->unwatch(*write_watch).has_value(), "idempotent before collection");
    check(left.reset().has_value(), "close only after unregister");
    check(duplicate->run_once().has_value(), "retire after safe close");
    check(duplicate->stop().has_value(), "stop duplicate loop");

    auto [hup_reader, hup_writer] = make_pipe();
    auto hup_loop = make_loop({.backend = kind});
    io_events reported = io_events::none;
    auto hup = hup_loop->watch(hup_reader.borrow(), io_events::none,
                              [&](io_events events) { reported = events; });
    check(hup.has_value() && hup_writer.reset().has_value(), "hangup fixture");
    check(hup_loop->run_once().has_value() && any(reported & io_events::hangup),
          "hangup delivered without requested interests");
    check(hup_loop->stop().has_value(), "stop hangup loop");

    auto [err_reader, err_writer] = make_pipe();
    auto err_loop = make_loop({.backend = kind});
    reported = io_events::none;
    auto error = err_loop->watch(err_writer.borrow(), io_events::none,
                                [&](io_events events) { reported = events; });
    check(error.has_value() && err_reader.reset().has_value(), "error fixture");
    check(err_loop->run_once().has_value() && any(reported & io_events::error),
          "error delivered without requested interests");
    check(err_loop->stop().has_value(), "stop error loop");

    auto [urgent_receiver, urgent_sender] = make_tcp_pair();
    auto urgent_loop = make_loop({.backend = kind});
    reported = io_events::none;
    auto priority = urgent_loop->watch(urgent_receiver.borrow(), io_events::priority,
                                       [&](io_events events) {
                                           reported = events;
                                           check(urgent_loop->stop().has_value(), "stop on priority");
                                       });
    check(priority.has_value(), "priority watch");
    check(::send(urgent_sender.native_handle(), "!", 1, MSG_OOB) == 1, "send OOB");
    check(urgent_loop->run().has_value() && any(reported & io_events::priority),
          "priority event");
    char urgent{};
    check(::recv(urgent_receiver.native_handle(), &urgent, 1, MSG_OOB) == 1 && urgent == '!',
          "receive OOB");
    check(urgent_loop->stop().has_value(), "stop priority loop");
}

auto poll_specific() -> void {
    auto [reader, writer] = make_pipe();
    auto loop = make_loop({.registration_capacity = 1});
    const auto doomed = reader.borrow();
    check(reader.reset().has_value(), "close before registering");
    for (int i = 0; i < 3; ++i) {
        auto invalid = loop->watch(doomed, io_events::readable, [](io_events) {});
        check(!invalid && invalid.error() == system_error_from_errno(EBADF),
              "closed fd rejected; failed admissions release registry capacity");
    }
    io_events reported = io_events::none;
    auto victim = loop->watch(writer.borrow(), io_events::writable,
                              [&](io_events events) { reported = events; });
    check(victim.has_value(), "valid watch after failures");
    // Deliberate violation of the documented borrower lifetime contract.
    check(writer.reset().has_value(), "invalidate a live borrowed descriptor");
    check(loop->run_once().has_value() && any(reported & io_events::invalid),
          "POLLNVAL exposed rather than silently dropped");
    check(victim->cancel().has_value() && loop->stop().has_value(), "retire invalid watch");
}

auto epoll_specific() -> void {
    auto regular = adopt(::open("/dev/null", O_RDONLY | O_CLOEXEC));
    auto loop = make_loop({.registration_capacity = 1, .backend = backend_kind::epoll});
    auto unsupported = loop->watch(regular.borrow(), io_events::readable, [](io_events) {});
    check(!unsupported && unsupported.error() == system_error_from_errno(EPERM),
          "epoll unsupported descriptor reports EPERM");
    auto [reader, writer] = make_pipe();
    auto watch = loop->watch(reader.borrow(), io_events::readable, [](io_events) {});
    check(watch.has_value(), "failed registration rolls back capacity");
    check(loop->unwatch(*watch).has_value() && reader.reset().has_value(),
          "unregister-before-close");
    check(loop->run_once().has_value() && loop->stop().has_value(), "epoll cleanup");
}

} // namespace

auto main() -> int {
    conformance(backend_kind::poll);
    conformance(backend_kind::epoll);
    poll_specific();
    epoll_specific();
}
