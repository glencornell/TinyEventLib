# TinyEventLib 2.0

Small, modern C++23 event runtime for Linux. This branch is the intentionally
breaking replacement for the original Qt-inspired educational project.
It is **under development**, not a production-ready release.

The implementation roadmap is in [the v2 design plan](docs/TinyEventLib-2.0-Plan.md)
and [tracking issue #1](https://github.com/glencornell/TinyEventLib/issues/1).

## Build environment

- CMake 3.25 or newer
- C++23 compiler and standard library; the configure-time check requires
  `std::expected` including monadic operations, `std::move_only_function`,
  `std::jthread` / stop tokens, and `std::invoke_r`.
- GCC 14 with libstdc++ 14 is the initial baseline. Clang 19 with libstdc++ 14
  is the second CI configuration. Older toolchains are not assumed supported;
  passing the feature probe is necessary but not a guarantee of full support.
- Linux; no external runtime or test-framework dependency.

For example:

```sh
cmake -S . -B build -DCMAKE_CXX_COMPILER=g++-14 -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

Use `-DTINYEVENT_BUILD_TESTS=OFF` when embedding the library or when tests
are not needed. `-DTINYEVENT_WARNINGS_AS_ERRORS=ON` enables strict project
warnings; `-DTINYEVENT_ENABLE_SANITIZERS=ON` instruments supported GNU/Clang builds.
Use `-DTINYEVENT_ENABLE_THREAD_SANITIZER=ON` separately for ThreadSanitizer.

The public CMake target is `tinyevent::tinyevent`. The canonical namespace is
`tinyevent`; `#include <tinyevent/tv.hpp>` opts into the shorthand `tv`.

Version 1 source, tests and examples are not part of this build. They remain
temporarily in the branch for reference until their replacements are covered,
and will remain available in Git history. No compatibility layer is planned.
The new event loop supports owner-thread task submission, bounded dispatch,
Linux poll/epoll descriptor watches, monotonic one-shot and phase-preserving
periodic timers, coordinated signalfd signal delivery, and eventfd-backed
thread-safe submission and cooperative stop handles, and optional structured
worker ownership through `event_loop_thread` (`std::jthread`). See the
[API contracts](docs/contracts.md) for current behavior and limitations.

For a fixed registration topology, opt into `runtime_profile::bounded`
during loop creation. Set capacities and register callbacks before the first
dispatch; later registration admissions are rejected. The library reuses
preallocated task nodes and wait/signal storage. This is not a hard real-time
guarantee, and user callback construction/execution can allocate. See
[performance measurements and benchmark instructions](docs/performance.md).
See the [reliability acceptance suite](docs/reliability.md) for deterministic
failure injection, lifetime and stress coverage, and verification limits.
For a runnable hardware-independent audio/control-plane workload, see
[the integration pilot](docs/audio-io-integration.md). Build it with
`-DTINYEVENT_BUILD_EXAMPLES=ON` (also built when tests are enabled). It
exercises complete native readiness sets, bounded periodic processing,
backpressure and coordinated signals on poll and epoll; it does not
claim actual ALSA/RTP hardware performance.

Linux is the sole v2 implementation target. No io_uring support is planned.
FreeRTOS feasibility is deferred until after the Linux release.
