# TinyEventLib

A small C++23 event runtime for Linux. Embed it in descriptor-driven
applications to coordinate nonblocking I/O, timers, tasks, signals and
cooperative thread shutdown without adopting an application framework.

- One owner thread per event loop; selectable level-triggered poll or epoll.
- Monotonic one-shot and periodic timers, scoped callback registrations.
- Thread-safe task submission and optional structured loop threads.
- Coordinated Linux signals, explicit descriptor ownership and typed errors.
- An optional bounded profile for predictable library-owned storage; not a
  hard real-time runtime.

## Quick start

Requires Linux, CMake 3.25+ and a C++23 compiler **and standard library**.
CI targets GCC 14/libstdc++ 14 and Clang 19/libstdc++ 14. Configure probes
`std::expected` (including monadic operations), `std::move_only_function`,
`std::jthread`/stop tokens and `std::invoke_r`. There are no third-party
runtime or test framework dependencies.

From a source checkout:

```sh
cmake -S . -B build -DCMAKE_CXX_COMPILER=g++-14 \
  -DCMAKE_BUILD_TYPE=Debug -DTINYEVENT_WARNINGS_AS_ERRORS=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
./build/tinyevent_quick_start epoll
```

Expect `Dispatched value: 42` and a successful exit. The
[quick start source](examples/quick_start.cpp) demonstrates checked
creation, a move-only task, a retained timer registration and terminal stop.
Try the [runnable examples](examples/README.md) next.

## Install and integrate

```sh
cmake -S . -B build-install -DCMAKE_CXX_COMPILER=g++-14 \
  -DCMAKE_BUILD_TYPE=Release -DTINYEVENT_BUILD_TESTS=OFF \
  -DTINYEVENT_INSTALL=ON
cmake --build build-install --parallel
cmake --install build-install --prefix "$HOME/.local/tinyevent"
```

In a separate application's CMakeLists.txt:

```cmake
cmake_minimum_required(VERSION 3.25)
project(MyApp LANGUAGES CXX)
find_package(TinyEventLib CONFIG REQUIRED)
add_executable(my_app main.cpp)
target_link_libraries(my_app PRIVATE tinyevent::tinyevent)
```

Copy an example source to `main.cpp`, then configure and build:

```sh
cmake -S . -B build -DCMAKE_CXX_COMPILER=g++-14 \
  -DCMAKE_PREFIX_PATH="$HOME/.local/tinyevent"
cmake --build build --parallel
./build/my_app poll
```

Alternatively embed the source with `add_subdirectory(path/to/TinyEventLib)`
and link the same target (omit `find_package`). The target exports C++23,
include paths and the thread dependency. Static is the default; select
`-DBUILD_SHARED_LIBS=ON` in a separate build for shared linkage. Use a
compatible compiler and standard-library ABI.

The canonical namespace is `tinyevent`. Include
`<tinyevent/tv.hpp>` explicitly for the optional `tv` alias.
Top-level builds enable tests, which build examples; set
`TINYEVENT_BUILD_EXAMPLES=ON` to build only examples and the library
when tests are disabled. Embedded builds default to library-only.

## Documentation

| Start here | Description |
| --- | --- |
| [User guide](docs/api.md) | API map, usage patterns, error handling, ownership and shutdown. |
| [Examples](examples/README.md) | Build/run commands and learning objectives for each program. |
| [API contracts](docs/contracts.md) | Precise thread, lifetime, cancellation, failure and capacity semantics. |
| [Architecture](docs/architecture.md) | Components, dispatch flow, dependencies and design rationale. |
| [Contributor guide](CONTRIBUTING.md) | Build and test workflow, coding standard and review expectations. |
| [Agent guide](AGENTS.md) | Repository map and runtime invariants for coding agents. |
| [Reliability](docs/reliability.md), [performance](docs/performance.md), [audio/I/O pilot](docs/audio-io-integration.md) | Verification evidence and limitations. |
| [Release checklist](docs/release-checklist.md) | Packaging, validation and approval gates. |

The runtime supports Linux only. No hard real-time latency, GUI/object
framework, audio/network protocol implementation or io_uring backend is
provided. FreeRTOS is a future feasibility consideration, not a supported
platform.

Licensed under the [MIT License](LICENSE).
