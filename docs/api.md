# TinyEventLib public API guide

TinyEventLib is a small Linux C++23 event runtime, not an application or
object framework. The canonical namespace is `tinyevent`. Include
`<tinyevent/tv.hpp>` explicitly in translation units where the global
shorthand `tv` is wanted. No other header creates the alias.

## Installation and consumption

Use CMake 3.25 or newer and GCC 14/libstdc++ 14 or Clang 19/libstdc++ 14
(the validated toolchains). A compiler must support the C++23 library
features, not merely accept a language flag. The build probes
`std::expected` with monadic operations, `std::move_only_function`,
`std::jthread` and stop tokens, and `std::invoke_r`.

Build the ordinary static library and install to a user-owned prefix:

```sh
cmake -S . -B build -DCMAKE_CXX_COMPILER=g++-14 \
  -DCMAKE_BUILD_TYPE=Release -DTINYEVENT_BUILD_TESTS=OFF \
  -DTINYEVENT_INSTALL=ON
cmake --build build --parallel
cmake --install build --prefix "$HOME/.local/tinyevent"
```

The source checkout is required for these commands. Add
`-DBUILD_SHARED_LIBS=ON` to build the versioned shared library instead
(in a separate build directory). Both are supported installation forms;
use a compatible compiler/standard-library ABI for the consumer. This
project does not promise binary compatibility across compilers, standard
libraries or unverified future versions. Use relative GNUInstallDirs
destinations to keep the installation relocatable. The install contains
the library, public headers, the necessary timer-template support header,
CMake package files, license and documentation/reference examples. No
test executables, benchmark executables, legacy headers or third-party
submodules are installed.

In an independent consumer project:

```cmake
cmake_minimum_required(VERSION 3.25)
project(MyApplication LANGUAGES CXX)

find_package(TinyEventLib 2 CONFIG REQUIRED)
add_executable(my_app main.cpp)
target_link_libraries(my_app PRIVATE tinyevent::tinyevent)
```

```sh
cmake -S . -B build -DCMAKE_CXX_COMPILER=g++-14 \
  -DCMAKE_PREFIX_PATH="$HOME/.local/tinyevent"
cmake --build build --parallel
```

The imported target propagates include paths, C++23 and
`Threads::Threads`. Warnings, sanitizers and test options are not consumer
requirements. If using the source directly, `add_subdirectory(path/to/TinyEventLib)`
exports the same target; tests, examples, benchmarks and installation
rules default to off for a subproject. Set those options explicitly if
wanted. Top-level ordinary builds default to installation enabled and
tests enabled. Examples are opt-in with `TINYEVENT_BUILD_EXAMPLES` (also
built when tests are enabled), benchmarks are separately opt-in.
Instrumented ASan/UBSan or TSan builds are development-only and must set
`TINYEVENT_INSTALL=OFF` (the default in a new instrumented build);
do not distribute a sanitizer-instrumented archive as a normal package.

## First event loop

The runnable [quick start](../examples/quick_start.cpp) shows a checked
factory, a move-only posted callback and a one-shot timer that stops the
loop. A minimal variant:

```cpp
#include <tinyevent/event_loop.hpp>
#include <tinyevent/tv.hpp>

#include <chrono>
#include <utility>

auto run() -> tv::result<void> {
    using namespace std::chrono_literals;
    tv::result<void> stopped;
    auto created = tv::event_loop::create({
        .backend = tv::backend_kind::epoll
    });
    if (!created) {
        return std::unexpected(created.error());
    }
    auto loop = std::move(*created);
    auto timer = loop->schedule_after(10ms, [&] {
        stopped = loop->stop();
    });
    if (!timer) {
        return std::unexpected(timer.error());
    }
    if (auto dispatched = loop->run(); !dispatched) {
        return dispatched;
    }
    return stopped;
}
```

Retain the registration. Discarding it immediately would request
cancellation and the loop might wait indefinitely. The timer does not
execute inline during registration. An ordinary owner-thread application
can also call nonblocking `run_once()` to integrate a dispatch turn into
an outer loop. Stop is terminal; create a new loop to restart.

## Choose a usage pattern

| Need | API and runnable example |
| --- | --- |
| Defer a callback to the owner | `post(task)`; [quick start](../examples/quick_start.cpp) |
| Schedule recurring or one-shot work | `schedule_at`, `schedule_after`, `schedule_every`; [periodic timer](../examples/periodic_timer.cpp) |
| Watch a nonblocking descriptor | `watch`, `update_watch`, `unwatch`; [descriptor watch](../examples/descriptor_watch.cpp) |
| Stop on a process signal | `signal_service::create`, `subscribe`, `close`; [signal shutdown](../examples/signal_shutdown.cpp) |
| Submit from another thread | `sender().post` / `request_stop`, optional `event_loop_thread`; [worker submission](../examples/worker_submission.cpp) |

See the [examples guide](../examples/README.md) for build/run commands,
expected output and resource lifetimes.

## Supported headers

| Include under `tinyevent/` | Public types and operations |
| --- | --- |
| `result.hpp` | `result<T> = std::expected<T, std::error_code>`, `runtime_errc`, error helpers |
| `task.hpp` | move-only `task` callable |
| `io_events.hpp` | typed readable/writable/priority interests and terminal reports; `io_callback` |
| `registration.hpp` | scoped move-only `registration`, `registration_id`, `active()`, `cancel()` |
| `event_loop.hpp` | factory, config, state, post, watch/update/unwatch, timers, run/run_once/stop, sender |
| `submission_handle.hpp` | copyable producer capability: post and request_stop |
| `event_loop_thread.hpp` | optional structured owner with start, sender, request_stop, join |
| `linux/unique_fd.hpp` | exclusive `unique_fd`, nonowning `borrowed_fd` |
| `linux/signal_service.hpp` | fixed-set coordinated Linux signal service and subscription |
| `tv.hpp` | explicit namespace alias (no transitive API includes) |

The installed `detail/timer_clock.hpp` is required by the timer templates.
Everything in `tinyevent::detail` is implementation-only, not a supported
extension or test API. Other detail headers are not installed. Public
types use standard C++ value and ownership types.

## Contracts to understand before integrating

- **Errors:** check every `[[nodiscard]] result`. Recoverable library
  errors use `runtime_errc`; OS failures preserve errno/system error
  codes. Callables can throw during construction before an API call.
  Exceptions from dispatched callbacks cause observable fail-stop
  (`callback_failed` or `allocation_failed`); no user exception crosses
  the dispatcher boundary.
- **Thread and lifetime:** construct, configure, run, stop and destroy a
  live loop on its owner. Never recursively dispatch or destroy an active
  loop from a callback. Keep captured borrowed objects alive until
  invocation has finished. Other threads receive their own copies of
  `sender()`, not a raw loop pointer. After a synchronized terminal
  stop, loop destruction may be handed off. For the optional worker, only
  the controller calls its request_stop/join/destructor; producers use
  the sender capability. Shutdown is cooperative; callbacks must return.
- **Descriptors and cancellation:** `unique_fd::adopt` takes exclusive
  ownership on success (caller retains ownership on failure). The loop
  borrows descriptors and never closes or alters their flags. Keep a
  scoped registration for each watch. Logical cancellation prevents a
  future claim, but cannot abort an executing callback or synchronize a
  borrowed fd's lifetime. Explicitly `unwatch` every watch **on the owner
  while the descriptor is still open** before closing/replacing it, or
  stop the loop first. Never close concurrently with a wait.
- **Readiness:** both poll and epoll are level-triggered with typed report
  flags; errors/hangups are returned even if not requested. Request only
  readable, writable or priority; do not keep a writable watch enabled
  with no work. Epoll may reject certain descriptor types; choose poll
  explicitly if needed. Each report is per logical registration, not a
  whole-device native array snapshot. See the
  [audio/I/O pilot](audio-io-integration.md) for a fresh nonblocking native
  poll adapter, bounded work and backpressure.
- **Timers:** use monotonic chrono deadlines. Periodic schedules preserve
  their phase and coalesce missed periods, rather than dispatching a
  burst. Relative positive delays round up to native ticks, and current
  kernel waits round up to milliseconds. There is no hard deadline
  guarantee. Avoid blocking I/O and unbounded drains in callbacks.
- **Signals:** create exactly one service on its loop owner before
  starting any participating threads. Supported managed signals are
  SIGINT, SIGTERM, SIGHUP, SIGQUIT, SIGUSR1 and SIGUSR2. No conventional
  asynchronous signal handler is installed. Other threads must inherit
  or coordinate the blocked set. Keep the owner loop alive through
  explicit service close; stop/join workers and quiesce signal producers
  before restoring the original mask. Pending POSIX signals are not
  silently discarded. See the exact [signal policy](contracts.md#coordinated-linux-signals).
- **Bounded mode:** choose capacities and register the fixed topology
  before first dispatch. No later new watch/timer/signal subscription is
  admitted. Existing interest updates, cancellation and terminal stop
  remain supported. Per-turn budgets limit dispatch counts, not callback
  wall time. Task queues are bounded and return backpressure; stop
  discards unclaimed tasks rather than promising a drain. Setup and
  callable construction can allocate; the measured sealed library-owned
  dispatch paths reuse storage but deallocation, user code, kernel
  allocations, mutex contention and scheduler jitter remain possible.
  General mode permits dynamic registrations.

## Handling backpressure and stopping

A full task queue returns `runtime_errc::capacity_exhausted`; decide in
the producer whether to drop, retry or apply upstream backpressure. Do not
spin or block the event owner waiting for capacity. Accepted work is not
a completion acknowledgement. If work must drain, coordinate acknowledgements
and quiesce producers before requesting terminal stop.

Call `stop()` on the owner or `sender().request_stop()` from a producer.
Check `run()` or worker `join()` for the terminal result. A returning
callback may finish, but unclaimed work is discarded. For deterministic
cleanup after a live watch, explicitly unwatch before closing its descriptor;
after terminal stop all watches are detached. Close any signal service on
its coordinating owner after workers have joined and before destroying its
referenced loop. Create a fresh loop to restart.

For precise failure semantics, ownership boundaries, stop/cancellation
rules and operating profiles, read the complete
[API contracts](contracts.md). Read the
[reliability acceptance report](reliability.md),
[performance report](performance.md) and
[representative integration report](audio-io-integration.md) for evidence
and caveats. This guide is not a replacement for those contracts.
