# TinyEventLib

A small C++23 event dispatching library for Linux. Run tasks, monotonic
timers, socket and descriptor readiness, and POSIX signals on one owner
thread. Use poll or epoll, submit work from other threads, and stop
cooperatively.

## First event loop

```cpp
#include <tinyevent/event_loop.hpp>
#include <tinyevent/tv.hpp>
#include <chrono>
#include <iostream>
#include <system_error>

auto main() -> int {
    using namespace std::chrono_literals;
    auto loop = tv::event_loop::create();
    if (!loop) {
        std::cerr << loop.error().message() << '\n';
        return 1;
    }
    auto timer = (*loop)->schedule_after(100ms, [&] {
        std::cout << "Timer fired\n";
        if (auto stopped = (*loop)->stop(); !stopped) {
            throw std::system_error(stopped.error());
        }
    });
    if (!timer) {
        std::cerr << timer.error().message() << '\n';
        return 1;
    }
    auto result = (*loop)->run();
    if (!result) {
        std::cerr << result.error().message() << '\n';
        return 1;
    }
    return 0;
}
```

Keep the timer registration alive until dispatch; destroying it cancels
the callback. The optional `tv` alias abbreviates `tinyevent`.

## Build and use

Requires Linux, CMake 3.25+, GCC 14 or Clang 19 with libstdc++ 14.
No third-party runtime dependencies.

```sh
cmake -S . -B build -DCMAKE_CXX_COMPILER=g++-14 \
  -DTINYEVENT_BUILD_TESTS=OFF -DTINYEVENT_BUILD_EXAMPLES=ON
cmake --build build --parallel
./build/tinyevent_quick_start
cmake --install build --prefix "$HOME/.local/tinyevent"
```

The bundled quick start prints `Dispatched value: 42`.
In your application's CMake project (save the timer snippet above as `main.cpp`):

```cmake
cmake_minimum_required(VERSION 3.25)
project(MyApp LANGUAGES CXX)
find_package(TinyEventLib CONFIG REQUIRED)
add_executable(my_app main.cpp)
target_link_libraries(my_app PRIVATE tinyevent::tinyevent)
```

From that application directory:

```sh
cmake -S . -B app-build -DCMAKE_CXX_COMPILER=g++-14 \
  -DCMAKE_PREFIX_PATH="$HOME/.local/tinyevent"
cmake --build app-build
./app-build/my_app
```

Alternatively use `add_subdirectory(path/to/TinyEventLib)` instead of
`find_package`.
The target supplies C++23, headers and thread linkage. Set
`BUILD_SHARED_LIBS=ON` for shared rather than static linkage.

## Learn more

- [User guide](docs/api.md) — choose APIs by task.
- [Examples](examples/README.md) — including a working TCP echo server.
- [Contracts](docs/contracts.md) — ownership, concurrency and precise behavior.
- [Architecture](docs/architecture.md) — how dispatch works.
- [Contributing](CONTRIBUTING.md) · [Agent guide](AGENTS.md)

[MIT license](LICENSE)
