# Runtime benchmarks

Run from a Linux source checkout in an unsanitized Release configuration:

```sh
cmake -S . -B build-perf -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_COMPILER=g++-14 -DTINYEVENT_BUILD_BENCHMARKS=ON \
  -DTINYEVENT_BUILD_TESTS=OFF
cmake --build build-perf --parallel
./build-perf/tinyevent_runtime_benchmark
```

Reports poll/epoll in general and bounded profiles, default capacities:

| Workload | Measurement |
| --- | --- |
| descriptor_dispatch | 10,000 writes and owner dispatches, 64 watched pipes |
| timer_jitter | 200 absolute deadlines, 2 ms apart; callback time minus deadline |
| task_throughput | 192,000 tasks, batches of 64 |
| producer_wake | 1,000 serial cross-thread posts (100 µs pause) |
| producer_wake_prebuilt | Same, constructing tasks before measurement |

The executable-local allocation probe counts C++ new requests (not C or
kernel allocation or deallocation). Timing includes probe overhead; wake
measurements do not prove the owner was blocked on each post. Percentiles
are sorted samples (index floor((N−1) × p/100)); maxima are observations,
not bounds. Bounded mode observed zero new requests in the measured
dispatch and prebuilt-wake paths, not on-demand callable construction.
No latency threshold sits in CI; measure your actual deployment.

## Recorded measurements

[Raw samples](performance-samples.txt), December 29, 2026: shared x86-64
Linux 6.18.64, AMD EPYC 9V74, GCC/libstdc++ 14.2, Release (-O3, -DNDEBUG),
ordinary scheduler; no pinning, real-time priority or page locking.
Three interleaved baseline/final trials; the baseline lacks the prebuilt
wake variant in its historical sample.

To reproduce the baseline at commit
`d14481118051ec91ff19191cbec2e2e7572cd162`, build that revision separately
and compile this revision's benchmark with its corresponding headers and
library, defining `TINYEVENT_BASELINE` and `TINYEVENT_COUNT_ALLOCATIONS`:

```sh
git worktree add --detach ../tinyevent-before d14481118051ec91ff19191cbec2e2e7572cd162
cmake -S ../tinyevent-before -B ../tinyevent-before/build \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=g++-14 \
  -DTINYEVENT_BUILD_TESTS=OFF
cmake --build ../tinyevent-before/build --parallel
g++-14 -std=c++23 -O3 -DNDEBUG -DTINYEVENT_BASELINE \
  -DTINYEVENT_COUNT_ALLOCATIONS -I../tinyevent-before/include -Itests/support \
  benchmarks/runtime_benchmark.cpp tests/support/allocation_probe.cpp \
  ../tinyevent-before/build/libtinyevent.a -pthread -o /tmp/tinyevent-before-bench
/tmp/tinyevent-before-bench
```
