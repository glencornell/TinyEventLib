# Runnable examples

All examples use the public API, check meaningful results and terminate
without external hardware, network services or interactive input. Select
`poll` (default) or `epoll` as the first argument.

## Build and run from source

From the repository root:

```sh
cmake -S . -B build -DCMAKE_CXX_COMPILER=g++-14 \
  -DTINYEVENT_BUILD_EXAMPLES=ON -DTINYEVENT_BUILD_TESTS=OFF
cmake --build build --parallel
./build/tinyevent_quick_start poll
./build/tinyevent_periodic_timer epoll
./build/tinyevent_descriptor_watch poll
./build/tinyevent_signal_shutdown epoll
./build/tinyevent_worker_submission poll
./build/tinyevent_audio_io_pilot epoll 12 worker
```

Use a fresh build with tests enabled to run every example on both backends:

```sh
cmake -S . -B build-test -DCMAKE_CXX_COMPILER=g++-14 \
  -DTINYEVENT_BUILD_TESTS=ON -DTINYEVENT_WARNINGS_AS_ERRORS=ON
cmake --build build-test --parallel
ctest --test-dir build-test --output-on-failure
```

## Choose an example

| Program / source | Expected behavior | What to learn |
| --- | --- | --- |
| [quick_start.cpp](quick_start.cpp) | `Dispatched value: 42` | Factory, checked results, move-only posted task, retained one-shot, cooperative stop. |
| [periodic_timer.cpp](periodic_timer.cpp) | `Tick 1`, `Tick 2`, `Tick 3`; exit | Positive recurring interval, owner cancellation inside a callback, terminal stop. Retain the handle and do not assume exact timing. |
| [descriptor_watch.cpp](descriptor_watch.cpp) | `Received: A` | Nonblocking close-on-exec pipe, fd adoption, borrowed watch and typed readiness, nonblocking turn, explicit unwatch before close. |
| [signal_shutdown.cpp](signal_shutdown.cpp) | SIGUSR1 received; loop stopped and service closed | Fixed managed set, retained subscription, deliberate process-local self-signal, owner-thread close outside dispatch. |
| [worker_submission.cpp](worker_submission.cpp) | `Worker dispatched value: 42; joined` | Copy sender capability, submit move-only task across threads, stop after work and join before reading captured state. |
| [audio_io_pilot.cpp](audio_io_pilot.cpp) | Summary of synthetic PCM blocks, readiness, timing and optional worker round trips | Bounded profile, aggregate native readiness and representative integration; not a hardware simulation or a real-time performance claim. See [pilot notes](../docs/audio-io-integration.md). |

The descriptor example intentionally reads one prewritten byte with no
competing reader. Real readiness handlers should handle EAGAIN, partial
transfers, terminal reports and bounded draining. Registration cancellation
alone does not authorize closing a borrowed fd.

The signal example blocks SIGUSR1 before constructing the service and
leaves that signal blocked until this short-lived process exits, so a
failed delivery cannot release its self-signal to the default action.
The service restores the prior mask on explicit close. In an application,
coordinate masks before creating workers and quiesce signal producers
and join workers before restoring the previous mask; pending signals are
not discarded. Do not treat POSIX signals as a reliable message queue.

The worker example requests stop from the dispatched task, not
immediately after submission: terminal stop can discard unclaimed tasks.
Keep all captured state alive until join. For details see the [API guide](../docs/api.md)
and [contracts](../docs/contracts.md).

## Build against an installed library

After [installing](../README.md#install-and-integrate) to the example
prefix, configure this directory as an independent consumer project:

```sh
cmake -S examples -B build-installed-examples \
  -DCMAKE_CXX_COMPILER=g++-14 \
  -DCMAKE_PREFIX_PATH="$HOME/.local/tinyevent"
cmake --build build-installed-examples --parallel
ctest --test-dir build-installed-examples --output-on-failure
```

You can also use the installed `share/doc/TinyEventLib/examples` directory
as the source (`-S`). Standalone audio pilot builds omit the developer-only
allocation probe; the normal repository's unsanitized builds enable it.
No timing threshold is asserted in example smoke tests. Each executable
returns a nonzero status for reported failure; tests have timeouts.
