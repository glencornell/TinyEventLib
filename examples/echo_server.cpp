// TCP echo server: one owner, level-triggered sockets and bounded output.
#include <tinyevent/event_loop.hpp>
#include <tinyevent/linux/signal_service.hpp>
#include <tinyevent/tv.hpp>

#include <array>
#include <cerrno>
#include <charconv>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <map>
#include <memory>
#include <netinet/in.h>
#include <stdexcept>
#include <string_view>
#include <sys/socket.h>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace {
using tv::io_events;

template<typename T>
auto checked(tv::result<T> result) -> T {
    if (!result) {
        throw std::system_error(result.error());
    }
    return std::move(*result);
}

auto checked(tv::result<void> result) -> void {
    if (!result) {
        throw std::system_error(result.error());
    }
}

auto syscheck(int rc, const char* operation) -> void {
    if (rc < 0) {
        throw std::system_error(tv::system_error_from_errno(errno), operation);
    }
}

auto own(int fd) -> tv::unique_fd {
    syscheck(fd, "socket");
    auto adopted = tv::unique_fd::adopt(fd);
    if (!adopted) {
        (void)::close(fd); // Adoption failure leaves ownership with us.
        throw std::system_error(adopted.error());
    }
    return std::move(*adopted);
}

struct connection {
    explicit connection(tv::unique_fd socket) : fd(std::move(socket)) {}

    tv::unique_fd fd;
    tv::registration watch;
    std::array<char, 4096> buffer{};
    std::size_t offset{};
    std::size_t pending{};
};

class echo_server {
public:
    echo_server(tv::backend_kind backend, std::uint16_t port)
        : listener_(own(::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0))),
          loop_(checked(tv::event_loop::create({.backend = backend}))) {
        const int reuse = 1;
        syscheck(::setsockopt(listener_.native_handle(), SOL_SOCKET, SO_REUSEADDR,
                             &reuse, sizeof(reuse)), "setsockopt");
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
        address.sin_port = ::htons(port);
        syscheck(::bind(listener_.native_handle(), reinterpret_cast<const sockaddr*>(&address),
                        sizeof(address)), "bind");
        syscheck(::listen(listener_.native_handle(), 64), "listen");
    }

    auto serve() -> void {
        // Declare the signal service after the loop; close it before destruction.
        const std::array managed{SIGINT, SIGTERM};
        auto signals = checked(tv::signal_service::create(*loop_, managed));
        auto interrupt = checked(signals->subscribe(SIGINT, [this](int) {
            checked(loop_->stop());
        }));
        auto terminate = checked(signals->subscribe(SIGTERM, [this](int) {
            checked(loop_->stop());
        }));
        listener_watch_ = checked(loop_->watch(listener_.borrow(), io_events::readable,
            [this](io_events events) { accept_ready(events); }));

        sockaddr_in address{};
        socklen_t length = sizeof(address);
        syscheck(::getsockname(listener_.native_handle(), reinterpret_cast<sockaddr*>(&address),
                              &length), "getsockname");
        std::cout << "Listening on 127.0.0.1:" << ::ntohs(address.sin_port)
                  << " (Ctrl-C to stop)" << std::endl;

        const auto result = loop_->run();
        checked(signals->close());
        checked(result); // run() detaches watches before sockets are destroyed.
    }

private:
    auto accept_ready(io_events events) -> void {
        if (tv::any(events & (io_events::error | io_events::hangup | io_events::invalid))) {
            throw std::runtime_error("Listener failed");
        }
        if (!tv::any(events & io_events::readable)) {
            return;
        }
        // Bound accept work and the number of connected clients.
        for (int accepted = 0; accepted < 16; ++accepted) {
            const int fd = ::accept4(listener_.native_handle(), nullptr, nullptr,
                                     SOCK_NONBLOCK | SOCK_CLOEXEC);
            if (fd < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    return;
                }
                if (errno == EINTR || errno == ECONNABORTED) {
                    continue;
                }
                syscheck(fd, "accept4");
            }
            auto socket = own(fd);
            if (clients_.size() >= 64) {
                continue; // RAII closes excess connections.
            }
            auto [position, inserted] = clients_.try_emplace(fd, std::move(socket));
            if (!inserted) {
                throw std::logic_error("Duplicate connection");
            }
            position->second.watch = checked(loop_->watch(position->second.fd.borrow(),
                io_events::readable, [this, fd](io_events ready) { client_ready(fd, ready); }));
        }
    }

    auto disconnect(int fd) -> void {
        auto position = clients_.find(fd);
        // Detach synchronously on the owner BEFORE erasing the fd owner.
        checked(loop_->unwatch(position->second.watch));
        clients_.erase(position);
    }

    auto client_ready(int fd, io_events events) -> void {
        auto& client = clients_.at(fd);
        const bool hangup = tv::any(events & io_events::hangup);
        if (tv::any(events & (io_events::error | io_events::invalid))) {
            disconnect(fd);
            return;
        }

        const bool was_writing = client.pending != 0;
        // Read one chunk at most. While output is pending, pause reads:
        // TCP flow control provides backpressure instead of growing a queue.
        if (!was_writing && (hangup || tv::any(events & io_events::readable))) {
            const auto count = ::recv(fd, client.buffer.data(), client.buffer.size(), 0);
            if (count == 0) {
                disconnect(fd); // EOF, after any outstanding output was sent.
                return;
            }
            if (count < 0) {
                if (errno == EINTR || (!hangup && (errno == EAGAIN || errno == EWOULDBLOCK))) {
                    return;
                }
                disconnect(fd);
                return;
            }
            client.offset = 0;
            client.pending = static_cast<std::size_t>(count);
        }

        // Try once per callback, including immediately after a read.
        if (client.pending != 0) {
            const auto count = ::send(fd, client.buffer.data() + client.offset,
                                      client.pending, MSG_NOSIGNAL);
            if (count > 0) {
                const auto sent = static_cast<std::size_t>(count);
                client.offset += sent;
                client.pending -= sent;
            } else if (count == 0 ||
                       (errno != EINTR &&
                        (hangup || (errno != EAGAIN && errno != EWOULDBLOCK)))) {
                disconnect(fd);
                return;
            }
        }

        const bool writing = client.pending != 0;
        if (writing != was_writing) {
            checked(loop_->update_watch(client.watch,
                writing ? io_events::writable : io_events::readable));
        }
    }

    tv::unique_fd listener_;
    tv::registration listener_watch_;
    std::map<int, connection> clients_;
    // Last member is destroyed first: stop/detach before closing any fd.
    std::unique_ptr<tv::event_loop> loop_;
};
} // namespace

auto main(int argc, char** argv) -> int {
    const auto name = argc > 1 ? std::string_view{argv[1]} : "epoll";
    unsigned int port = 9090;
    if (argc == 3) {
        const std::string_view input{argv[2]};
        const auto parsed = std::from_chars(input.data(), input.data() + input.size(), port);
        if (parsed.ec != std::errc{} || parsed.ptr != input.data() + input.size() || port > 65535) {
            std::cerr << "Invalid port\n";
            return EXIT_FAILURE;
        }
    }
    if (argc > 3 || (name != "poll" && name != "epoll")) {
        std::cerr << "Usage: tinyevent_echo_server [poll|epoll] [port]\n";
        return EXIT_FAILURE;
    }
    try {
        echo_server server{name == "poll" ? tv::backend_kind::poll : tv::backend_kind::epoll,
                           static_cast<std::uint16_t>(port)};
        server.serve();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
