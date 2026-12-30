# TinyEventLib 2.0

Small, modern C++23 event runtime for Linux. The `v2` branch is the
intentionally breaking successor to the Qt-inspired educational project
and is a **release candidate pending maintainer approval**, not a
published release.

TinyEventLib provides owner-thread dispatch, Linux poll/epoll readiness,
monotonic timers, coordinated POSIX signals, bounded task submission and
cooperative shutdown. An optional structured loop thread uses
`std::jthread`/stop tokens. It is not an application, GUI or object
framework.

## Build and test

Requirements:

- Linux; CMake 3.25 or newer.
- C++23 compiler and standard library. Validated: GCC 14/libstdc++ 14 and
  Clang 19/libstdc++ 14. Configure checks `std::expected` (including monadic
  operations), `std::move_only_function`, `std::jthread`/stop tokens and
  `std::invoke_r`. Other configurations are not claimed supported merely
  because the probe passes.
- No external runtime or test framework dependency beyond the C++/POSIX
  toolchain.

```sh
cmake -S . -B build -DCMAKE_CXX_COMPILER=g++-14 \
  -DCMAKE_BUILD_TYPE=Debug -DTINYEVENT_WARNINGS_AS_ERRORS=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
./build/tinyevent_quick_start epoll
```

The standalone quick start and synthetic audio/I/O pilot are built when
tests are enabled, or explicitly with `-DTINYEVENT_BUILD_EXAMPLES=ON`.
Use `-DTINYEVENT_BUILD_TESTS=OFF` for a library-only build. Enable the
informational benchmark with `-DTINYEVENT_BUILD_BENCHMARKS=ON` in a
separate unsanitized build.

Use `-DTINYEVENT_ENABLE_SANITIZERS=ON` for ASan/UBSan or separately
`-DTINYEVENT_ENABLE_THREAD_SANITIZER=ON` for TSan. Instrumented builds are
for development, not installation; configure them with
`-DTINYEVENT_INSTALL=OFF`. CI enables leak detection and halt-on-error.

## Install and consume

```sh
cmake -S . -B release-build -DCMAKE_CXX_COMPILER=g++-14 \
  -DCMAKE_BUILD_TYPE=Release -DTINYEVENT_BUILD_TESTS=OFF \
  -DTINYEVENT_INSTALL=ON
cmake --build release-build --parallel
cmake --install release-build --prefix "$HOME/.local/tinyevent"
```

The default is a static library. Use `-DBUILD_SHARED_LIBS=ON` in a
separate build for a versioned shared library. The install exports a
relocatable CMake package with the supported headers and documentation.
In a consumer CMake project:

```cmake
find_package(TinyEventLib 2 CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE tinyevent::tinyevent)
```

Configure the consumer with
`-DCMAKE_PREFIX_PATH="$HOME/.local/tinyevent"`. The target carries
C++23, includes and the Threads dependency; use a compatible
compiler/standard library. Source embedding with `add_subdirectory`
also exposes `tinyevent::tinyevent`, with tests/examples/benchmarks and
install rules off by default.

## API and operating model

The canonical namespace is `tinyevent`; explicitly include
`<tinyevent/tv.hpp>` for the shorthand `tv`.

- Recoverable operations use checked `[[nodiscard]] std::expected` results.
- The loop has one owner. Other threads use a copied submission handle,
  not the loop itself. Stop is terminal and cooperative.
- Descriptor ownership is explicit; borrowed fd registrations must be
  synchronously detached before the fd is closed/replaced, or stop first.
- Move-only callbacks and scoped registrations replace Qt-style objects
  and custom callable wrappers. Signal service mask coordination must
  precede worker creation, with worker join before mask restoration.
- General mode permits dynamic registration. Bounded mode seals the
  topology at first dispatch; pre-register callbacks and choose capacities
  before running. It reuses runtime-owned storage on supported paths.
  This does not restrict user callback allocation/time or guarantee
  hard real-time latency.

Start with the [API guide](docs/api.md), then read the detailed
[API contracts](docs/contracts.md). The
[quick start source](examples/quick_start.cpp) is a compiled example.
The [audio/I/O pilot](docs/audio-io-integration.md) uses synthetic PCM
blocks, native aggregate readiness and optional worker round trips; it
does not demonstrate actual ALSA/RTP performance.

## Verification and release

See the [V2 coding standard](docs/coding-standard.md) for function syntax,
API conventions and the opt-in Clang-Tidy style check.

- [Reliability acceptance](docs/reliability.md)
- [Performance evidence and limitations](docs/performance.md)
- [Integration and downstream migration](docs/audio-io-integration.md)
- [Release-candidate checklist](docs/release-checklist.md)
- [Design plan](docs/TinyEventLib-2.0-Plan.md) and
  [modernization tracker](https://github.com/glencornell/TinyEventLib/issues/1)

V1 Qt-era files are removed from the V2 release tree, with the historical
implementation available in Git history. No backward compatibility,
io_uring, general-purpose framework or FreeRTOS port is planned for 2.0.
FreeRTOS feasibility is deferred until after the Linux release.

Licensed under the [MIT License](LICENSE).
