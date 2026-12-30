# Contributing to TinyEventLib

Read the [architecture](docs/architecture.md), [API contracts](docs/contracts.md)
and [coding standard](docs/coding-standard.md) before changing runtime behavior.
Keep the public surface small; use the issue tracker to discuss new scope or
changes to guarantees before implementation.

## Develop and validate

Use a Linux source checkout, CMake 3.25+, GCC 14/libstdc++ 14 or
Clang 19/libstdc++ 14.

```sh
cmake -S . -B build-debug -DCMAKE_CXX_COMPILER=g++-14 \
  -DCMAKE_BUILD_TYPE=Debug -DTINYEVENT_WARNINGS_AS_ERRORS=ON
cmake --build build-debug --parallel
ctest --test-dir build-debug --output-on-failure
```

Repeat in a fresh build directory for Release. For Clang 19 on CI's x86-64
Ubuntu toolchain, use `-DCMAKE_CXX_COMPILER=clang++-19` and
`-DCMAKE_CXX_FLAGS=--gcc-install-dir=/usr/lib/gcc/x86_64-linux-gnu/14`;
adjust the GCC installation path for your system.

Run separate instrumented builds (never combine these options):

```sh
cmake -S . -B build-asan -DCMAKE_CXX_COMPILER=g++-14 \
  -DCMAKE_BUILD_TYPE=Debug -DTINYEVENT_WARNINGS_AS_ERRORS=ON \
  -DTINYEVENT_ENABLE_SANITIZERS=ON -DTINYEVENT_INSTALL=OFF
cmake --build build-asan --parallel
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 \
  ctest --test-dir build-asan --output-on-failure
```

For TSan, use a new build with Clang 19, the GCC installation flag above,
`TINYEVENT_ENABLE_THREAD_SANITIZER=ON`, `TINYEVENT_INSTALL=OFF` and
`TSAN_OPTIONS=halt_on_error=1` when running CTest.

Install Clang-Tidy 19 and run `bash tools/check-style.sh` to enforce
trailing return types. After editing documentation, run
`python3 tools/check-docs.py` from the checkout. CI checks both.

For packaging or public header changes, run the independent consumer
and installed examples check from a library-only Release build:

```sh
cmake -S . -B build-package -DCMAKE_CXX_COMPILER=g++-14 \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_LIBDIR=lib \
  -DTINYEVENT_INSTALL=ON -DTINYEVENT_BUILD_TESTS=OFF
cmake --build build-package --parallel
cmake "-DBUILD_DIR=$PWD/build-package" "-DSOURCE_DIR=$PWD" \
  -DCXX=g++-14 -DSHARED=OFF -P tests/consumer/check_install.cmake
```

Repeat with a separate shared-library build (`BUILD_SHARED_LIBS=ON`,
`SHARED=ON`). See the [release checklist](docs/release-checklist.md) for the
complete matrix.

## Make a change

1. Branch from the active integration branch. Link the issue and explain the
   intended behavior, constraints and tests.
2. Follow the [coding standard](docs/coding-standard.md): C++23, explicit
   trailing return types, lower_snake_case, checked results, RAII, four-space
   indentation and consistent local formatting. Keep unrelated edits separate.
3. Add focused regression tests for new or changed behavior. Exercise both
   backends for shared semantics, setup/teardown and failure paths for resource
   changes, and synchronized cross-thread tests for concurrency. Prefer virtual
   clocks and explicit synchronization over sleep-based correctness assertions.
4. Update affected public-header comments, contracts, architecture and examples
   in the same change. Explain new limitations; do not inflate performance or
   platform claims.
5. Open a focused PR with verification commands/results, gaps, and design
   trade-offs. Review against the contracts; require passing relevant CI and
   maintainer approval before a release or default-branch integration.

No generated build artifacts or consumer-specific application code belong in
the library. Keep developer options private to project targets.
