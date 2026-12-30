#!/usr/bin/env bash
# Opt-in development tooling; never required for building/consuming the library.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build_dir="${1:-$root/build-style}"
build_dir="$(mkdir -p "$build_dir" && cd "$build_dir" && pwd)"
compiler="${CXX:-clang++-19}"
tidy="${CLANG_TIDY:-clang-tidy-19}"
gcc_install_dir="${GCC_INSTALL_DIR:-/usr/lib/gcc/x86_64-linux-gnu/14}"
jobs="${STYLE_JOBS:-2}"
flags="--gcc-install-dir=$gcc_install_dir"
config="--config-file=$root/.clang-tidy"

"$tidy" --version
# Use the supported Clang/GCC standard library combination, and actual project
# compilation flags; configure only (the style check does not need a link).
cmake -S "$root" -B "$build_dir/runtime" \
    -DCMAKE_CXX_COMPILER="$compiler" \
    -DCMAKE_CXX_FLAGS="$flags" \
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
    -DCMAKE_BUILD_TYPE=Debug \
    -DBUILD_SHARED_LIBS=OFF \
    -DTINYEVENT_BUILD_TESTS=ON \
    -DTINYEVENT_BUILD_EXAMPLES=ON \
    -DTINYEVENT_BUILD_BENCHMARKS=ON \
    -DTINYEVENT_ENABLE_SANITIZERS=OFF \
    -DTINYEVENT_ENABLE_THREAD_SANITIZER=OFF \
    -DTINYEVENT_INSTALL=OFF

# Include the generated one-header translation units to check every library
# header (even those not used by a particular runtime or test translation unit).
find "$root/src" "$root/tests/runtime" "$root/tests/support" \
    "$root/examples" "$root/benchmarks" -name '*.cpp' ! -name nodiscard_probe.cpp -print0 \
    | xargs -0 -r -P "$jobs" -n 1 "$tidy" "$config" -p "$build_dir/runtime"
find "$build_dir/runtime/tests/runtime" -name 'header_*.cpp' -print0 \
    | xargs -0 -r -P "$jobs" -n 1 "$tidy" "$config" -p "$build_dir/runtime"

# The nodiscard probe is deliberately not a normal build target. Check its
# positive configuration so the expected negative compilation is not linted.
"$tidy" "$config" "$root/tests/runtime/nodiscard_probe.cpp" -- \
    -std=c++23 "$flags" -I"$root/include" -DPROBE=1

# The consumer project is intentionally independent of the runtime build.
cmake -S "$root/tests/consumer" -B "$build_dir/consumer" \
    -DTINY_TEST_SOURCE="$root" \
    -DCMAKE_CXX_COMPILER="$compiler" \
    -DCMAKE_CXX_FLAGS="$flags" \
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
"$tidy" "$config" -p "$build_dir/consumer" \
    "$root/tests/consumer/main.cpp" "$root/tests/consumer/canonical.cpp"

# Positive and negative controls: verify that the configured check accepts the
# new syntax and that diagnostics fail the process for the old syntax.
printf 'auto style_probe() -> int { return 0; }\n' > "$build_dir/style_good.cpp"
printf 'int style_probe() { return 0; }\n' > "$build_dir/style_bad.cpp"
"$tidy" "$config" "$build_dir/style_good.cpp" -- -std=c++23 "$flags"
if "$tidy" "$config" "$build_dir/style_bad.cpp" -- -std=c++23 "$flags" \
    > "$build_dir/style_bad.log" 2>&1; then
    echo "Expected the trailing-return-type check to reject the leading return type." >&2
    exit 1
fi
if ! grep -q '\[modernize-use-trailing-return-type' "$build_dir/style_bad.log"; then
    cat "$build_dir/style_bad.log" >&2
    exit 1
fi
echo "TinyEventLib style checks passed."
