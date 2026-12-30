# TV-12: Allocation and latency measurements

## Decision

The original runtime baseline allocated temporary native wait buffers and ready
batches on each kernel wait, a list node for each accepted task, and a
temporary signal subscription snapshot on each delivered signal record.
Periodic timer rescheduling already reused its deadline map node. These
were library-owned allocations; changing callable representation would not
address them.

The current runtime reuses wait/signal buffers, reserves task queue nodes
at startup, and offers a bounded, sealed-registration profile (see
[contracts](contracts.md#bounded-steady-state-profile-tv-12)). Existing
`std::move_only_function` is retained. The bounded profile reserves
worst-case wait buffers using configured capacity and allocates each
callback/registration during setup, not after sealing. The task pool
reserves **task_capacity** list nodes at creation, so both profiles incur
that startup memory/allocation cost in exchange for predictable queue
storage. Nodes move between free and published lists via splice; callable
moves and destruction occur outside the queue mutex. There is no custom
allocator or PMR fallback.

## Repeatable benchmark

Use an unsanitized Release build, optionally with an isolated CPU on your
target machine. The benchmark executable is not a library dependency.

```sh
cmake -S . -B build-perf -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_COMPILER=g++-14 \
  -DTINYEVENT_BUILD_BENCHMARKS=ON \
  -DTINYEVENT_WARNINGS_AS_ERRORS=ON
cmake --build build-perf --parallel
./build-perf/tinyevent_runtime_benchmark
ctest --test-dir build-perf --output-on-failure
```

It prints both poll and epoll, for general and bounded profiles. Repeat
runs under comparable machine load and record the actual build, kernel,
CPU, scheduling policy and affinity. CI builds and runs the benchmark in
the two Release jobs; no timing threshold gates CI.

The measurement executable replaces C++ global new/new[] and aligned and
nothrow variants, counts requests with a relaxed atomic and delegates
storage to malloc/posix_memalign. The probe is **not** linked into the
library and does not count direct C allocation, kernel allocation or
deallocation. Its presence affects absolute timing. Sanitizer builds
exercise functional tests without replacing their allocation interceptors.
The bounded profile CTest asserts zero observed C++ allocations for
library-owned dispatch and supported operations; benchmarks report
observations rather than asserting latency.

All workloads use default loop capacities (1024 task, readiness and timer
records; budgets of 64 per turn). The measured interval begins after
creation, registration and benchmark sample storage allocation; no warm-up
dispatch is excluded. Worker startup is excluded from wake timing; in
general mode the first worker wait may race the start of counting.

| Workload | Definition |
| --- | --- |
| descriptor_dispatch | 64 pipes monitored, one readable per turn; 10,000 iterations; from immediately before pipe write to completed callback read (includes write, nonblocking run_once, dispatch and read) |
| timer_jitter | 200 preregistered absolute one-shot deadlines, spaced 2 ms apart with initial 20 ms lead; observed callback time minus deadline (includes scheduler and millisecond wait granularity) |
| task_throughput | 3,000 nonblocking turns of 64 owner-posted small callbacks (192,000 tasks); total accepted and executed tasks per second |
| producer_wake | 1,000 serial cross-thread posts; 100 us pause before each to encourage idle wait; time from before callable construction/post to callback entry; includes user callable construction |
| producer_wake_prebuilt | Same timing from before post to callback entry, but all owning task objects constructed before measurement; the producer moves each task into its submission |

The wake test is not proof that the worker is in a kernel wait at every
sample. A semaphore acknowledges each delivery. Percentiles are sorted
sample quantiles (index floor((N-1) × p/100)); maximum is the worst
observed sample, not an upper bound. Raw and prebuilt wake results
intentionally distinguish allocation during caller-side callable
construction from library admission/dispatch. A task built from a
four-reference lambda may allocate on the supported standard library.
The prebuilt benchmark excludes those initial task allocations.

### Reproduce the original baseline

The measurements before this change used commit
`d14481118051ec91ff19191cbec2e2e7572cd162`.
Build that revision in a separate checkout and use the benchmark source
from the current checkout with the baseline compile definition; do not
mix different revisions' public headers and libraries.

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

## Measured sample
 
Recorded December 29, 2026 on a shared x86-64 Linux 6.18.64 execution
environment exposing AMD EPYC 9V74 CPU model, GCC 14.2.0/libstdc++ 14,
CMake Release (-O3, -DNDEBUG for the runtime), ordinary scheduler with
no CPU pinning, no real-time priority or page locking. The original
baseline executable was compiled and measured before code changes; it
was retained and run again in three interleaved baseline/final trials
after building the final executable. The initial baseline harness did
not include the prebuilt wake variant; the current harness can reproduce
it using the baseline macro. Results below summarize the three
interleaved trials: medians of each trial's quantiles/throughput and
the largest observed maximum. Allocation counts are the observed range,
not timings. Full per-trial output: [performance-samples.txt](performance-samples.txt).

### Allocation requests during the measurement interval

| Backend / profile | 10,000 descriptor dispatches | 200 timers | 192,000 tasks | 1,000 wake posts (constructing callable) | 1,000 wake posts (prebuilt task) |
| --- | ---: | ---: | ---: | ---: | ---: |
| poll / before | 30,000 | 338–400 | 198,000 | 4,000 | Not measured |
| poll / general | 3 | 2 | 2 | 1,000 | 0 |
| poll / bounded | 0 | 0 | 0 | 1,000 | 0 |
| epoll / before | 20,000 | 193–198 | 195,000 | 3,000 | Not measured |
| epoll / general | 2 | 1 | 1 | 1,000 | 0 |
| epoll / bounded | 0 | 0 | 0 | 1,000 | 0 |

### Observed latency

All values in microseconds (µs); three-trial median P50/P95/P99 and
worst maximum. The prebuilt wake row removes callable construction
from the measured path.

| Backend / profile | Workload | P50 | P95 | P99 | Worst observed |
| --- | --- | ---: | ---: | ---: | ---: |
| poll / before | descriptor_dispatch | 1.88 | 2.62 | 14.69 | 1,812.20 |
| poll / before | timer_jitter | 672.19 | 1,116.00 | 2,643.15 | 13,211.49 |
| poll / before | producer_wake | 11.82 | 83.39 | 233.25 | 951.05 |
| poll / general | descriptor_dispatch | 1.84 | 2.38 | 11.97 | 2,693.38 |
| poll / general | timer_jitter | 605.79 | 1,236.02 | 2,439.85 | 49,377.83 |
| poll / general | producer_wake | 10.59 | 90.06 | 292.65 | 4,460.23 |
| poll / general | producer_wake_prebuilt | 10.65 | 113.38 | 271.73 | 3,095.54 |
| poll / bounded | descriptor_dispatch | 1.89 | 2.38 | 5.37 | 1,679.78 |
| poll / bounded | timer_jitter | 643.13 | 1,109.62 | 1,740.76 | 47,972.45 |
| poll / bounded | producer_wake | 11.15 | 100.63 | 243.31 | 2,857.48 |
| poll / bounded | producer_wake_prebuilt | 10.27 | 110.01 | 589.29 | 5,396.98 |
| epoll / before | descriptor_dispatch | 0.97 | 1.15 | 1.81 | 655.43 |
| epoll / before | timer_jitter | 662.95 | 1,313.89 | 2,406.91 | 8,890.82 |
| epoll / before | producer_wake | 14.30 | 144.45 | 522.41 | 10,951.22 |
| epoll / general | descriptor_dispatch | 0.93 | 1.47 | 3.58 | 6,676.64 |
| epoll / general | timer_jitter | 641.13 | 1,133.41 | 2,693.50 | 10,898.30 |
| epoll / general | producer_wake | 10.23 | 29.90 | 132.00 | 4,177.08 |
| epoll / general | producer_wake_prebuilt | 10.15 | 37.49 | 157.66 | 9,379.26 |
| epoll / bounded | descriptor_dispatch | 0.91 | 1.24 | 1.95 | 4,825.06 |
| epoll / bounded | timer_jitter | 635.35 | 1,095.74 | 1,820.72 | 2,699.89 |
| epoll / bounded | producer_wake | 10.70 | 266.36 | 1,499.42 | 5,346.63 |
| epoll / bounded | producer_wake_prebuilt | 10.13 | 125.92 | 351.75 | 4,378.79 |

### Task throughput

| Backend / profile | Median tasks/s | Trial range tasks/s |
| --- | ---: | ---: |
| poll / before | 8,228,250 | 7,761,520–9,232,700 |
| poll / general | 5,934,990 | 2,945,960–7,470,330 |
| poll / bounded | 5,165,570 | 4,596,520–7,472,140 |
| epoll / before | 6,638,520 | 4,800,150–8,471,530 |
| epoll / general | 6,418,460 | 5,685,070–6,744,360 |
| epoll / bounded | 5,244,910 | 3,885,080–7,391,400 |

### Interpretation and release boundary

- The bounded profile observed zero C++ allocation requests during measured
  readiness, timer, task throughput and **preconstructed-task** wake
  workloads on both backends. The functional bounded test independently
  checks signals, first-turn storage, capacity overflow, cancellation,
  partial batches and shutdown.
- The on-demand wake workload still constructs one allocating callable per
  submission on this standard-library configuration. This is caller-owned
  storage, not queue storage. It is intentionally measured rather than
  hidden; the runtime cannot portably introspect a move_only_function's
  allocation policy. No custom callable wrapper is justified by these
  measurements alone.
- General mode reuses storage, but may allocate when growing wait buffers
  or admitting new registrations. Strict mode rejects new registrations
  after its first dispatch and fails rather than growing reserved wait
  or signal buffers.
- Epoll has a lower sparse-ready descriptor median in these samples;
  poll reconstructs its descriptor array each wait. Timer jitter includes
  the millisecond kernel timeout granularity and shared-host scheduling.
  Wake tails, throughput and worst observed samples vary across trials;
  these are **not** guaranteed improvements or real-time bounds. The
  preallocated queue trades setup memory and synchronization for
  allocation-free library-owned submission.
- These synthetic measurements establish the instrumentation and validate
  the bounded allocation contract. They do not represent a loaded audio
  DSP or RTP workload. Agree numerical latency and jitter requirements
  with the target consumer workload during TV-14 (#15), then measure there
  before making release performance claims. No hard-real-time claim is
  made; no arbitrary latency threshold is imposed in CI.

TV-14 follow-up: the [hardware-independent audio and I/O integration pilot](audio-io-integration.md)
measures a 5 ms nominal periodic synthetic workload including native
aggregate readiness and optional worker round trips. The results show
zero counted C++ allocations in the measured bounded path but missed
nominal slots on a shared host. Consumer hardware/SLO validation remains a
separate gate; the microbenchmarks and pilot are not real-time guarantees.
