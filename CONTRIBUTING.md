# Contributing

Read [architecture](docs/architecture.md), [contracts](docs/contracts.md)
and the [coding standard](docs/coding-standard.md). Work in a source
checkout; discuss public API or scope changes in an issue before coding.

## Build and validate

```sh
cmake -S . -B build-test -DCMAKE_CXX_COMPILER=g++-14 \
  -DCMAKE_BUILD_TYPE=Debug -DTINYEVENT_WARNINGS_AS_ERRORS=ON \
  -DTINYEVENT_BUILD_TESTS=ON -DTINYEVENT_BUILD_EXAMPLES=OFF
cmake --build build-test --parallel
ctest --test-dir build-test --output-on-failure --no-tests=error
bash tools/check-style.sh
python3 tools/check-docs.py
```

Use fresh build directories for other profiles. CI exercises GCC 14 and
Clang 19/libstdc++ 14, Debug/Release, ASan/UBSan/LSan and Clang TSan;
Clang-Tidy 19 checks first-party code. For Clang on the CI x86-64 toolchain,
use `-DCMAKE_CXX_COMPILER=clang++-19` and
`-DCMAKE_CXX_FLAGS=--gcc-install-dir=/usr/lib/gcc/x86_64-linux-gnu/14`.

- ASan/UBSan: `TINYEVENT_ENABLE_SANITIZERS=ON` and
  `TINYEVENT_INSTALL=OFF`; set
  `ASAN_OPTIONS=detect_leaks=1:halt_on_error=1` and `UBSAN_OPTIONS=halt_on_error=1`.
- TSan: separate Clang build with `TINYEVENT_ENABLE_THREAD_SANITIZER=ON`,
  `TINYEVENT_INSTALL=OFF`, `TSAN_OPTIONS=halt_on_error=1`.
- Packaging: clean static/shared Release builds with
  `TINYEVENT_BUILD_TESTS=OFF`, `TINYEVENT_BUILD_EXAMPLES=OFF`,
  `TINYEVENT_INSTALL=ON` and `CMAKE_INSTALL_LIBDIR=lib`
  (shared: `BUILD_SHARED_LIBS=ON`). Run
  `cmake "-DBUILD_DIR=$PWD/build-package" "-DSOURCE_DIR=$PWD" -DCXX=g++-14 -DSHARED=OFF -P tests/consumer/check_install.cmake`
  (adjust build directory, compiler, flags and linkage).
- Examples are opt-in, independent programs. Build with
  `TINYEVENT_BUILD_EXAMPLES=ON`; run manually. Never register them as tests.

## Submit changes

Add focused regression tests in `tests/`; exercise poll and epoll where
applicable, including failure paths and synchronized races. Use injected
clocks instead of sleep-based correctness. Keep implementation details
private; update relevant public contracts and examples in the same change.
Include verification results and limitations in the PR.

Before default-branch integration or release, require all blocking issues
resolved, green CI on the exact candidate (including installed and embedded
consumers, examples compilation and documentation links), and maintainer
approval. Do not publish releases from version metadata alone.
