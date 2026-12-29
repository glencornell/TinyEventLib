# TV-13: Runtime reliability and regression acceptance

This is the verification work package for the rewritten C++23 runtime, not
a compatibility layer for the Qt-inspired v1 API. It turns the original review
findings into behavior checks using actual poll/epoll, controlled error
injection, and injected monotonic time.

## Acceptance matrix

| Original concern / runtime contract | Regression coverage |
| --- | --- |
| Ambiguous object and descriptor ownership | `unique_fd_test`, compile-time ownership checks in `baseline`, close/partial-setup injection, isolated fatal-contract checks |
| Cancelled or stale callbacks and descriptor-number reuse | `registration_test`, `readiness_test`, exact fd-number reuse while a readiness snapshot is still pending in `reliability_test` |
| Callback mutation, invalidation and shutdown ordering | `event_loop_test`, `registration_test`, `signal_service_test`, reentrant queue moves/destructors in `bounded_profile_test`, forced failure and destruction ordering in `fault_injection_test` |
| Read/write/error/priority interest semantics | Shared `readiness_test` on poll and epoll (duplicate watches, update, HUP/ERR, priority, invalid poll descriptor and unsupported epoll descriptor); forced epoll ADD/MOD/DEL rollback |
| Unbounded or inconsistent timer and queue paths | `timer_test` virtual clock, periodic phase/coalescing and overflow, `submission_test` bounded FIFO, `bounded_profile_test` allocation contract, independent 96-timer model across 200 time steps per backend |
| Lifetime races and blocked shutdown | `submission_test` synchronized producer/idle shutdown and teardown, `event_loop_thread_test` initializer/stop/join/restart, 25 synchronized off-owner cancellation-during-claim trials per backend |
| Signal delivery, partial setup, mask restoration | `signal_service_test`, `event_loop_thread_test` worker mask inheritance, failure injection for pthread_sigmask/signalfd/watch setup, failed detach and mask restoration retry, signal read faults and throwing signal callback |
| Silent failure and cleanup paths | `fault_injection_test` verifies errno preservation, rejected wake publication and reusable capacity, interrupted and short transfers, and terminal invalidation/owned descriptor closure |
| Build/test gaps and unchecked results | Each header compiled alone, static ownership assertions, seven positive/negative `[[nodiscard]]` compiler probes, warnings-as-errors, explicit GCC/Clang Debug/Release and ASan/UBSan/LSan/TSan CI |

## Confirmed fixes

- `unique_fd::adopt` now retries F_GETFD on EINTR, preserving ownership
  and the actual terminal error. Linux close is still issued **once**, even
  when the result reports EINTR.
- Partial loop creation now preserves the backend-before-wake-descriptor
  destruction order, including failed wake attachment and allocation/
  reservation failure. The backend is a borrower, not the owner of the
  wake descriptor.
- Clang UBSan with halt-on-error exposed undefined behavior in an epoll
  lookup: Linux's packed epoll_event token was passed directly to a
  reference-taking map lookup. Copy the token by value into an aligned
  local before lookup. Existing epoll readiness tests reproduce the defect
  under Clang UBSan; no sanitizers or checks were suppressed.
- Destruction of a live event loop on the wrong thread now fails fast,
  consistently with the structured worker and signal service. Recursive
  destruction from a dispatched callback remains fatal. Synchronized
  transfer of an already-stopped loop for destruction remains permitted.
  The child processes assert the explicit terminate-handler exit code,
  rather than treating arbitrary crashes as success.

## Fault injection

The default static-library build adds a test-only GNU-compatible linker
`--wrap` harness for fcntl, close, eventfd, epoll_create1, epoll_ctl,
signalfd, pthread_sigmask, read and write. It forwards all unselected calls
to the real function and selects only an explicitly armed thread-local
one-shot fault. Poll/epoll wait faults are covered by their existing injected
wait functions. No wrapper, mutable error switch or allocation fault hook
is part of production library code. Unexpected wrappers' fcntl commands
are rejected in the fixture; the runtime uses argumentless F_GETFD only.
Short signal reads in the test consume the real blocked record before
returning the synthetic short count/error, so pending signals are not
accidentally released to their default disposition.

The syscall test also runs under sanitizer profiles. Unsanitized Debug and
Release additionally use the executable-local allocation probe with
failure-after-N injection to sweep startup, watch, timer, signal-service
creation and signal-subscription allocations until a successful attempt.
They verify typed failures, rollback/recovery, masks and owned descriptor
cleanup. Allocation replacements are deliberately not linked under
sanitizers, to preserve the sanitizer allocator interceptors. The
link-time fault test is built only for the static library (the normal CI
configuration); other conformance and reliability tests also work with
shared-library builds.

Deterministic stress tests use an independently calculated timer model
with a fixed pseudo-random sequence and a virtual clock. When running
against actual Linux waits, that injected timeline is deliberately kept
in the actual past so a nonblocking turn never introduces a real timing
dependency. Cancellation races synchronize via latches. Fatal-contract
tests execute in separate processes. No correctness assertion depends on
a sleep duration. The real timer and TCP priority integration tests
assert delivery, not a specific latency.

## Running the suite

```sh
cmake -S . -B build-debug -DCMAKE_CXX_COMPILER=g++-14 \
  -DCMAKE_BUILD_TYPE=Debug -DTINYEVENT_WARNINGS_AS_ERRORS=ON
cmake --build build-debug --parallel
ctest --test-dir build-debug --output-on-failure
```

Use `-DTINYEVENT_ENABLE_SANITIZERS=ON` for a separate ASan/UBSan build;
enable leak detection and halt on sanitizer errors. Use
`-DTINYEVENT_ENABLE_THREAD_SANITIZER=ON` for a separate TSan build.
CI runs both compilers in Debug, Release and ASan/UBSan/LSan, plus Clang
TSan. It explicitly enables leak detection and error-halting. The
performance benchmark in Release CI is informational, not a wall-clock
threshold test. The nodiscard test runs the configured compiler with
`-Werror=unused-result`; each expression must compile when checked and
must fail for a nodiscard/unused-result diagnostic when ignored.

## Remaining limits

This is evidence-based verification, not a proof of absence of all defects.
A borrowed descriptor may not be closed concurrently with the loop;
logical off-owner cancellation does not synchronize resource teardown.
An application must coordinate managed signal masks before spawning
workers, quiesce signal producers before restoring masks, and keep signal
services' referenced loop alive through close. An unreportable teardown
failure or violation of the documented fatal ownership contract terminates.
A failed stop wake is observable; the caller may retry, and a truly
broken kernel wake channel cannot guarantee interrupting an indefinite
wait. Long-running callbacks remain cooperatively cancellable only.
The allocation-free claim is limited to the documented sealed-profile
library-owned paths; kernel scheduling, callable construction/destruction
and user callback code are outside the guarantee.

No known release-blocking reliability defect remains after the verified
regression gates, but consumer-specific integration/performance (TV-14),
install/export and packaging (TV-15), and maintainer release approval
remain required. FreeRTOS feasibility is deferred; io_uring remains out
of scope.
