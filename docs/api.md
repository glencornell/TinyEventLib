# User guide

Use the [quickstart](../README.md#first-event-loop) to create a loop. All
public declarations are in `tinyevent`; add `<tinyevent/tv.hpp>` to use
the alias `tv`. The library returns `result<T>` (`std::expected<T,
std::error_code>`) for recoverable failures: check it before using a value.

## Choose an operation

Assume `loop` refers to an `event_loop` on its owner thread. The snippets
show individual operations; see the linked programs for error handling and
complete setup.

| To do this | Call |
| --- | --- |
| Dispatch until stopped | `loop.run()` |
| Perform one nonblocking turn | `loop.run_once()` |
| Defer work to the owner | `loop.post(task)` |
| Run once after a delay | `loop.schedule_after(duration, task)` |
| Run at a steady-clock deadline | `loop.schedule_at(deadline, task)` |
| Run periodically | `loop.schedule_every(interval, task)` |
| Watch a descriptor | `loop.watch(fd, interests, callback)` |
| Change readiness interests | `loop.update_watch(registration, interests)` |
| Detach a descriptor | `loop.unwatch(registration)` |
| Stop dispatch permanently | `loop.stop()` |

### Timers and tasks

```cpp
using namespace std::chrono_literals;
auto queued = loop.post([] { /* deferred work */ });
auto timer = loop.schedule_every(1s, [] { /* periodic work */ });
```

Retain the timer registration; call `timer->cancel()` after checking the
result to stop future delivery. Tasks and timer callbacks own move-only
callables. Periodic timers coalesce missed intervals rather than catching
up in a burst. See [periodic_timer.cpp](../examples/periodic_timer.cpp).

### Socket and descriptor readiness

```cpp
auto watch = loop.watch(socket.borrow(), tv::io_events::readable,
    [&](tv::io_events events) {
        if (tv::any(events & tv::io_events::readable)) {
            // Perform nonblocking read/recv; handle partial I/O and EAGAIN.
        }
    });
```

Include `<tinyevent/linux/unique_fd.hpp>`. Use `unique_fd::adopt(fd)`
for exclusive ownership of an open socket; `borrow()` does not transfer it.
Request readable, writable or priority; handle error, hangup and invalid
reports too. Enable writable interest only when data is pending. Before
closing the socket, successfully unwatch **every** live registration for
that fd, or stop the loop. Cancellation alone does not detach the fd.

The [TCP echo server](../examples/echo_server.cpp) demonstrates accepts,
partial I/O, interest changes, backpressure and safe connection removal.

### Cross-thread work

On the owner, copy `loop.sender()` to a producer. Use its `post(task)`
and `request_stop()` from other threads. Never share the loop object for
dispatch. A full queue returns `runtime_errc::capacity_exhausted`; decide
whether to retry or apply backpressure outside the event owner.

Include `<tinyevent/event_loop_thread.hpp>`. Use
`event_loop_thread::start(config, initializer)` to create a dedicated
worker owner. The controller calls `request_stop()` and `join()`; a
producer uses a sender. See [worker_submission.cpp](../examples/worker_submission.cpp).

### Signals and shutdown

Include `<tinyevent/linux/signal_service.hpp>`. Create `signal_service`
on the owner before workers; subscribe to managed
signals such as SIGINT or SIGTERM. The callbacks run on the loop, not in an
asynchronous signal handler. Stop the loop, stop/join participating workers,
quiesce signal producers and explicitly close the service before destroying
the loop. See [signal_shutdown.cpp](../examples/signal_shutdown.cpp).

Stop is terminal and discards unclaimed work. If work must finish, arrange
acknowledgements **before** stop. Create a new loop to restart.

## Configure the runtime

```cpp
auto loop = tv::event_loop::create({
    .task_capacity = 256,
    .registration_capacity = 128,
    .backend = tv::backend_kind::epoll
});
```

Default: poll, dynamic registration, 1024 queued tasks and registrations
per category, 64 dispatches per category per turn. Choose
`runtime_profile::bounded` when the registration topology is fixed before
dispatch and allocation behavior matters. It is not a hard real-time
guarantee.

For exact error, lifetime, timing, affinity and bounded-profile semantics,
read the [API contracts](contracts.md).
