# Examples

These are standalone programs, not tests. Build from the repository root:

```sh
cmake -S . -B build -DCMAKE_CXX_COMPILER=g++-14 \
  -DTINYEVENT_BUILD_TESTS=OFF -DTINYEVENT_BUILD_EXAMPLES=ON
cmake --build build --parallel
```

| Program | Demonstrates |
| --- | --- |
| [quick_start](quick_start.cpp) | Post a move-only task, retain a one-shot timer and stop. Prints 42. |
| [periodic_timer](periodic_timer.cpp) | Cancel a recurring timer after three ticks. |
| [descriptor_watch](descriptor_watch.cpp) | Adopt a nonblocking pipe, read a byte and unwatch before close. |
| [signal_shutdown](signal_shutdown.cpp) | Wait for Ctrl-C or SIGTERM and close the signal service on the owner. |
| [worker_submission](worker_submission.cpp) | Submit across threads, stop after work, join. |
| [echo_server](echo_server.cpp) | Real TCP accepts, nonblocking reads/writes, backpressure, connection teardown. |

Run `./build/tinyevent_<program> [poll|epoll]`.

## TCP echo server

```sh
./build/tinyevent_echo_server epoll 9090
```

In another terminal, connect with Netcat:

```sh
nc 127.0.0.1 9090
```

Type a line: the server echoes it. Connect multiple clients; Ctrl-C
stops the server. Port 0 selects an available port.

The server listens only on loopback, handles up to 64 clients and buffers
one 4 KiB chunk per client. It pauses reading while output is pending,
switches to writable interest on partial sends, synchronously detaches
before closing sockets, and ignores SIGPIPE through MSG_NOSIGNAL.
This is a teaching server, not a production service; no TLS, authentication,
idle timeout or application protocol is implemented.

## Use the installed library

After [installation](../README.md#build-and-use), build all examples against
the package (use the installed examples directory as `-S` if desired):

```sh
cmake -S examples -B build-examples \
  -DCMAKE_CXX_COMPILER=g++-14 \
  -DCMAKE_PREFIX_PATH="$HOME/.local/tinyevent"
cmake --build build-examples --parallel
```

CI compiles examples separately; only programs under `tests/` define tests.
