# TinyEventLib 2.0 — Modernization and implementation plan

**Date:** 2026-12-29  
**Status:** Proposed implementation baseline (revised: Linux only for 2.0; no io_uring; future FreeRTOS feasibility)  
**Baseline:** [main @ 905d5f5](https://github.com/glencornell/TinyEventLib/commit/905d5f5b9c275264a09c406c2dc57daf010434f6)  
**Target:** C++23, Linux-only initial implementation, minimal dependency footprint
**Issue tracker:** [TinyEventLib 2.0](https://github.com/glencornell/TinyEventLib/issues/1)

## 1. Purpose

TinyEventLib 1.x served as an experiment in understanding Qt's event model. Version 2.0 is a purpose-built modern C++ event runtime, not a Qt replacement. It will provide a small reliable execution context for low-latency, descriptor-driven applications, including audio processing and networking. Correctness and maintainability are prerequisites to optimization. It should be easy to embed without imposing an application framework.

**No backward compatibility is required.** Do not retain features, names, wrapper APIs, or inheritance simply because they existed before. Use standard library types and idioms wherever they express the intended semantics. The original work remains available in Git history.

## 2. Scope and feature decisions

| Legacy feature | v2 decision | Rationale |
|---|---|---|
| QCoreApplication / QEventLoop / QAbstractEventDispatcher | Replace with one explicitly owned event_loop and small backend interface | One authoritative dispatch and lifecycle model; no global instance or application wrapper |
| QEventDispatcherUNIX | Rebuild as poll reference backend, then add epoll | Separate OS waiting from dispatch; readiness-based semantics first |
| QTimer | Replace with centralized timer scheduler and RAII registration | Monotonic deadlines, cancellation, bounded dispatch |
| QSocketNotifier | Replace with generic descriptor watch and typed readiness flags | Support borrowed resources, read/write/error/hang-up, independent registration identity |
| QPosixSignal | Replace with coordinated Linux signal service | Signal delivery in ordinary loop context and explicit mask policy |
| QObject, parent-child ownership, deleteLater | Remove | Direct values, RAII and explicit ownership; no general object tree |
| QEvent, posted polymorphic events, event filters | Remove | Owned tasks and typed callbacks suffice; no general event hierarchy |
| QProperty | Remove | Application-specific state observation is not core runtime functionality |
| QSignal, generic signal/slot bus | Remove from initial scope | Runtime registration callbacks satisfy current needs; generic multicast requires concrete justification |
| QIODevice / QIODeviceBase | Remove | No generic device, socket, or stream framework; consumers own their domain I/O |
| function_ref, method_ref, callable_ref | Remove from runtime core | Prefer standard owned callable wrappers, direct templates and std::invoke_r; borrowed-callable API only if proven needed |
| Optional thread integration | Add a minimal event-loop thread adapter | std::jthread; no generic thread pool or worker framework |
| io_uring | Excluded | No support or investigation planned |
| FreeRTOS | Future feasibility only | Preserve clean platform boundaries now; no port or dependency in v2 |

Other explicit non-goals: Qt API compatibility; GUI or application framework; property bindings; generic object introspection; audio/network protocol APIs; cross-platform implementation beyond Linux in v2; embedded/Arduino port; FreeRTOS implementation in v2; io_uring support; coroutine framework; C++ modules; speculative executors; unconditional hard-real-time guarantees. FreeRTOS may be evaluated after the stable Linux release; io_uring is explicitly out of scope with no planned support. Revisit optional features only when a real consumer need and maintenance trade-off are documented.

## 3. API conventions and modern C++ requirements

- Canonical namespace: `tinyevent`. Provide the exact shorthand `namespace tv = ::tinyevent;` in the opt-in header `<tinyevent/tv.hpp>`. Do not inject the short alias into every translation unit or create a duplicate API. Documentation can use either spelling with the relevant include.
- Prefer standard-library-style lower_snake_case for types/functions, scoped enums, namespaced public headers, and the exported CMake target `tinyevent::tinyevent`. Keep surface area small and avoid implementation types in the public API.
- Language minimum C++23; feature-check required library facilities rather than assume language mode is sufficient. Document supported compiler + standard-library pairs. No mandatory third-party runtime dependencies.
- `std::expected<T, std::error_code>` for recoverable failures, including void results; use `std::optional` only for optional values. Capture errno promptly. Define library-specific error category, callback exception boundary, startup errors, and capacity/stop states. Expected is not a blanket exception-elimination or allocation guarantee.
- `[[nodiscard]]` on meaningful results and live registration handles; use expressive diagnostics where ignoring a handle cancels the operation. Use `explicit`, `noexcept` when justified, `override`, `= delete`, and const correctness.
- Value members by default; `std::unique_ptr` for exclusive dynamic ownership, `std::shared_ptr/std::weak_ptr` only where genuine sharing or safe handle invalidation warrants them. Raw pointers/references/spans may borrow with explicit lifetimes. No unresolved owning raw pointers or silent implicit ownership transfer.
- Prefer `std::move_only_function` for owned callbacks; no empty invocation. Use concepts / requires and `std::invoke_r` at generic adapter boundaries. `std::function_ref` is C++26; do not assume it exists in C++23. A non-owning callable is not an owned persistent subscription.
- `std::chrono::steady_clock` with strongly typed durations/time points, `std::span` and `std::byte` for borrowed byte ranges, `enum class` and `std::to_underlying`, `std::source_location` for optional diagnostics, ranges/standard algorithms when they clarify intent. Keep logging/formatting off real-time paths. Avoid experimental or speculative facilities; use dedicated RAII rather than relying on nonstandard scope guards.
- `std::jthread`, `std::stop_token`, `std::stop_callback` and standard synchronization facilities for concurrency. Cooperative stop must also wake an OS wait; joining must not occur on the joined thread.
- Maintain self-contained headers, readable code, shallow abstractions, single-responsibility components, direct tests and clear contracts. Avoid custom allocators/type erasure/lock-free algorithms until justified.

## 4. Proposed architecture

```mermaid
flowchart TD
  App[Consumer application] --> Loop[Explicit event_loop]
  Loop --> Tasks[Owned tasks and wake-up]
  Loop --> Timers[Monotonic scheduler]
  Loop --> Registry[Registration and retirement]
  Loop --> Signals[Optional signal service]
  Registry --> Backend[Readiness backend]
  Backend --> Poll[poll]
  Backend --> Epoll[epoll]
  Signals --> SFD[signalfd]
  Tasks --> EFD[eventfd]
  Worker[Optional event_loop_thread] --> Loop
```

- **event_loop:** one owner thread; explicit start/run/run_once/stop states; task submission, readiness, timers, and retirement; fair bounded batches; no nested dispatch in initial scope.
- **registration:** move-only scoped handle with stable identity (generation checks or equivalent); cancellation immediately prevents future deliveries as specified; active callback storage is retired only at safe dispatch boundaries. Handles outliving a stopped/destroyed loop are inert or otherwise explicitly safe. Owner-thread cancellation contract must be explicit; only designated operations are cross-thread safe.
- **readiness backend:** poll first, epoll second; level-triggered semantics and typed event flags; OS wait returns a batch, not application callbacks. Separate descriptor ownership from registration; document borrowed FD unregister-before-close; support device descriptor groups without adding device-specific APIs. Invalid/unsupported descriptor types and OS errors fail visibly.
- **timer scheduler:** absolute monotonic deadlines; a heap or equivalent justified by simplicity and measured scale; default periodic phase preservation with coalesced missed intervals. Reject nonpositive recurring intervals. Optional timerfd only if warranted.
- **signal service:** a coordinated managed set and designated dispatcher; prepare masks before workers start and document supported ownership, rollback, and restore/disposition policy. Scope ordinary asynchronous signals, no synchronous fault or uncatchable signal abstraction. No user logic in a traditional async signal handler.
- **thread adapter:** optional jthread, stop token + eventfd wake-up; only submit/stop via documented thread-safe path, no general-purpose pool. Clear startup and shutdown ordering. No global mutable dispatcher.
- **platform boundary:** keep core task, timer, registration, cancellation and execution contracts free of Linux system headers where practical. Isolate descriptor readiness, signal/wake-up sources and Linux thread adapters in platform-specific implementation or capability-specific headers. Do not generalize or emulate POSIX facilities to anticipate an RTOS; FreeRTOS feasibility is separate post-release work.
- **memory:** configurable general-purpose profile and opt-in bounded profile. Measure first. Reserve startup storage; avoid runtime allocations in the defined pre-registered dispatch path, explicitly reject overflow or unsupported admissions. PMR resources may support bounded storage, but neither PMR nor move_only_function automatically guarantees allocation-free execution. User callbacks and kernel scheduling remain outside the guarantee.

Illustrative API sketch; names/signatures may evolve as contracts are implemented:

```cpp
#include <tinyevent/event_loop.hpp>
#include <tinyevent/tv.hpp>
#include <chrono>
#include <expected>
#include <functional>
#include <memory>
#include <system_error>

using namespace std::chrono_literals;

// Proposed signatures, not existing code:
namespace tinyevent {
    template<class T = void>
    using result = std::expected<T, std::error_code>;

    using task = std::move_only_function<void()>;
    // [[nodiscard]] result<std::unique_ptr<event_loop>> event_loop::create(config);
    // [[nodiscard]] result<registration> event_loop::watch(borrowed_fd, io_events, io_callback);
    // [[nodiscard]] result<registration> event_loop::schedule_every(duration, task);
    // [[nodiscard]] result<void> event_loop::post(task);
    // [[nodiscard]] result<void> event_loop::run();
}
```

Consumer code checks every result, retains live registration handles for the desired lifetime, and coordinates stop before destroying dependent resources. Do not make the loop movable if its address is part of registration state; the factory ownership and handle lifetime strategy must be settled in TV-04/05.

## 5. Reliability and release criteria

The v1 review identified ambiguous ownership, lifecycle gaps, inconsistent queue paths, timer/descriptor registration deficiencies, incomplete readiness handling, signal-mask restoration issues, and gaps in build/test coverage. These motivate behavioral acceptance requirements, not preservation of the old implementation.

- Every public API has explicit ownership, threading, cancellation, and error semantics.
- OS errors are observable and cleanup is deterministic; no global dispatcher or implicit resource lifetime.
- No work executes after its registration is effectively cancelled; active callback handling and shutdown have clear policy.
- Shared conformance suite for poll/epoll; injected clocks and OS fault simulation; ordinary signal tests isolated in subprocesses.
- GCC/Clang debug and release CI, warning policy, ASan/UBSan/LSan and TSan as applicable; header self-containment, tests of install/export and examples.
- Benchmarks for latency, jitter, throughput, wake-up and allocation counts; document workload and environment. No unmeasured hard-real-time claims.
- No unresolved P0 issue at release. Future FreeRTOS feasibility does not gate 2.0. No io_uring support is planned. Use a representative consumer integration and explicit maintainer release approval.

## 6. Work packages and dependency order

P0 = release-blocking foundational/reliability requirement; P1 = required integration or shipping capability; P3 = deferred investigation. Dependencies use stable TV identifiers; GitHub issues will reference the corresponding generated issue numbers.

| ID | Phase | Priority | Work package | Depends on |
|---|---|---|---|---|
| TV-01 | Foundation | P0 | Establish C++23 project baseline and retire Qt-era API | — |
| TV-02 | Foundation | P0 | Define typed errors, API contracts, and callback policy | TV-01 |
| TV-03 | Foundation | P0 | Implement explicit owned and borrowed file descriptor types | TV-02 |
| TV-04 | Core | P0 | Implement lifecycle-safe registration handles and cancellation semantics | TV-02 |
| TV-05 | Core | P0 | Build the minimal single-owner event loop and bounded run semantics | TV-03, TV-04 |
| TV-06 | Core | P0 | Implement poll readiness backend and descriptor watches | TV-05 |
| TV-07 | Core | P0 | Implement monotonic one-shot and periodic timer scheduling | TV-05, TV-06 |
| TV-08 | Linux services | P1 | Implement epoll backend and enforce readiness conformance | TV-06, TV-07 |
| TV-09 | Linux services | P0 | Implement coordinated Linux POSIX signal service using signalfd | TV-03, TV-05, TV-06 |
| TV-10 | Linux services | P0 | Implement eventfd wake-up and thread-safe task submission | TV-05, TV-06 |
| TV-11 | Concurrency | P1 | Add structured event-loop thread lifecycle with jthread and stop_token | TV-09, TV-10 |
| TV-12 | Performance | P1 | Measure latency and allocations; introduce bounded steady-state profile | TV-07, TV-08, TV-10 |
| TV-13 | Verification | P0 | Complete runtime reliability and regression acceptance suite | TV-07, TV-08, TV-09, TV-10, TV-11 |
| TV-14 | Integration | P1 | Validate runtime against representative low-latency audio and I/O workloads | TV-09, TV-11, TV-12, TV-13 |
| TV-15 | Release | P1 | Document and package the minimal TinyEventLib 2.0 API | TV-12, TV-13, TV-14 |
| TV-16 | Deferred / decision gate | P3 | Assess future FreeRTOS portability (feasibility only; post-2.0) | TV-15 |

Implementation progresses Foundation → Core → Linux services → Concurrency → Verification / Performance → Integration → Release. Parallel work is possible when dependencies are satisfied. The primary release path is TV-01 through TV-15; TV-16 is a post-2.0 FreeRTOS feasibility study only.

## 7. Work package definitions and acceptance criteria

### TV-01 — Establish C++23 project baseline and retire Qt-era API

**Phase:** Foundation · **Priority:** P0 · **Depends on:** None

Create the v2 build skeleton and canonical public include tree. Start from a deliberately breaking API: remove Qt naming, global dispatcher linkage, object/property/event abstractions, legacy callable wrappers, and obsolete examples/tests from the v2 build; remove the old implementation from v2 once its replacement coverage exists. Keep historical code in main/history, not in compatibility wrappers. Establish `tinyevent` and the opt-in global `tv` alias in `<tinyevent/tv.hpp>`. Keep platform-neutral core headers separated from Linux-specific capability headers and implementation; document the Linux-only v2 build. Do not set up FreeRTOS builds.

Acceptance criteria:
- [ ] CMake target `tinyevent::tinyevent`, public include layout, C++23 required with compiler extensions disabled.
- [ ] Check library support for `std::expected` (including monadic operations if used), `std::move_only_function` and `std::jthread`; fail clearly when unsupported.
- [ ] Build and tests work on documented GCC/libstdc++ and Clang/standard-library combinations; tests/examples optional, no mandatory external test downloads for consumers.
- [ ] All public headers self-contained; CI runs debug/release, warnings, and ASan/UBSan where supported.
- [ ] No Qt-compatible API or global initialization/forced-link dependency in the new public target.

### TV-02 — Define typed errors, API contracts, and callback policy

**Phase:** Foundation · **Priority:** P0 · **Depends on:** TV-01

Establish `result<T> = std::expected<T, std::error_code>`, a small runtime error category, `[[nodiscard]]` policy, exception boundaries, and documented preconditions. Use standard owned move-only callbacks; reject empty callbacks at API entry, and do not promise arbitrary callback storage is allocation-free.

Acceptance criteria:
- [ ] Recoverable failures have stable error codes, including invalid registration, capacity exhausted, stopping/stopped, unsupported operation and syscall failures.
- [ ] Capture system errors at the point of failure; no silent failure or unconditional logging, no leaked exceptions from destructors.
- [ ] Document handling of callback exceptions, allocation failures, cancellation and fatal invariants; choose and test behavior.
- [ ] Use `std::move_only_function` by default, non-empty contracts, `std::invoke_r` if generic invocation is needed, and concepts only where useful.
- [ ] Tests exercise success and representative error paths without requiring consumers to parse strings.

### TV-03 — Implement explicit owned and borrowed file descriptor types

**Phase:** Foundation · **Priority:** P0 · **Depends on:** TV-02

Implement move-only `unique_fd` and lightweight `borrowed_fd`. Separate descriptor ownership from readiness registration. Limit the library to runtime-related descriptor ownership and wrappers; do not build socket or generic I/O frameworks.

Acceptance criteria:
- [ ] Exactly one owner, moved-from/invalid states well-defined, no copying or implicit ownership transfer, explicit release/reset and borrowed access.
- [ ] Owned internal descriptors use atomic nonblocking/close-on-exec creation where applicable; borrowed descriptors are never silently closed or reconfigured.
- [ ] Syscall failures propagate as typed errors, close behavior is documented, and destructors do not throw.
- [ ] Tests cover movement, explicit release, invalid descriptor handling, and scope cleanup.

### TV-04 — Implement lifecycle-safe registration handles and cancellation semantics

**Phase:** Core · **Priority:** P0 · **Depends on:** TV-02

Design registration identity independent of integer descriptors or object addresses. Use move-only nodiscard handles, generation-aware state, explicit cancellation, deferred retirement while callbacks are in flight, and safe loop shutdown. Reuse this mechanism for readiness and timers rather than inventing separate QObject lifetimes.

Acceptance criteria:
- [ ] Discarding a successful live handle cancels its registration; move transfers ownership; cancellation is idempotent.
- [ ] Define owner-thread rules for handles, including destruction after loop shutdown and behavior of cross-thread stop/post; no dereference of expired loop state.
- [ ] Cancellation/replacement invalidates pending delivery by registration identity; active callback state is retained until safe reclamation.
- [ ] Document semantics for self-cancellation, cancellation of another registration, registration during dispatch, and rejecting nested run/dispatch.
- [ ] Deterministic lifecycle tests validate callback ordering and cancellation; no dangling registrations or unchecked receiver ownership.

### TV-05 — Build the minimal single-owner event loop and bounded run semantics

**Phase:** Core · **Priority:** P0 · **Depends on:** TV-03, TV-04

Implement explicitly owned `event_loop` with no process-global dispatcher, `run`, nonblocking `run_once`, stop, and owner-thread task posting. Define a small backend contract for readiness notifications and an internal wake-up hook, not a speculative multi-model abstraction. Integrate registrations, time budgets and deferred retirement. Keep task, timer and lifecycle logic independent of Linux syscall details behind the existing narrow backend/capability seams; no generalized RTOS interface or implementation now.

Acceptance criteria:
- [ ] One event loop implementation governs posted tasks, readiness, timers and retirement; no QObject or polymorphic posted-event system.
- [ ] Loop states and stop behavior are documented; nested execution fails deterministically; callbacks execute on the loop owner thread.
- [ ] Bounded per-turn work budgets prevent one event class monopolizing dispatch; task queue capacity/backpressure is explicit.
- [ ] No blocking wait when runnable work or stop is pending; no fixed periodic idle polling requirement.
- [ ] Fake backend and deterministic tests validate ordering, fairness, exception policy and shutdown; API usable without worker threads.

### TV-06 — Implement poll readiness backend and descriptor watches

**Phase:** Core · **Priority:** P0 · **Depends on:** TV-05

Implement `poll` as the first reference readiness backend, expose typed `io_events`, and register borrowed descriptors using durable tokens. Support independent I/O interest updates, including an aggregate mask per descriptor where needed; provide enough readiness information for consumers to interpret multi-descriptor device groups.

Acceptance criteria:
- [ ] Readable, writable, priority/exceptional, error, hang-up, invalid descriptor and interruption behavior are defined and tested; invalid inputs fail visibly.
- [ ] Registration identity remains valid across administrative changes; duplicate-interest policy explicit; cancellation and interest changes take effect by contract.
- [ ] No hidden descriptor ownership or flag modifications for borrowed resources; document unregister-before-close contract.
- [ ] Conformance tests for pipes/socket pairs, read and write readiness, error/hang-up, reconfiguration and shutdown; no tests depend on arbitrary sleeps.
- [ ] Backend wait accepts explicit timeout/deadline policy and returns ready registrations without executing user code.

### TV-07 — Implement monotonic one-shot and periodic timer scheduling

**Phase:** Core · **Priority:** P0 · **Depends on:** TV-05, TV-06

Centralized timer scheduler using `std::chrono::steady_clock`, absolute deadlines and cancellation handles. Default periodic policy preserves phase and coalesces missed periods; no unlimited catch-up. Keep timerfd optional until measured need.

Acceptance criteria:
- [ ] Support schedule_at, schedule_after, schedule_every and cancellation/restart semantics; zero/negative periodic intervals are rejected, immediate one-shot behavior documented.
- [ ] Dispatcher calculates the next deadline from live registrations, not stale per-object state; no callbacks after cancellation becomes effective.
- [ ] Deadlines and duration conversions validated; periodic scheduling has documented missed-deadline policy and overflow limits.
- [ ] Injectable clock and fake backend cover immediate/late expiration, ordering, missed periods, cancellation/restart, shutdown and bounded dispatch.
- [ ] No self-deleting heap timer objects or user-facing deleteLater API.

### TV-08 — Implement epoll backend and enforce readiness conformance

**Phase:** Linux services · **Priority:** P1 · **Depends on:** TV-06, TV-07

Add Linux epoll readiness backend after the reference poll semantics stabilize. Default to level-triggered readiness; preserve descriptor registration identity and typed results. Explicitly handle capabilities and unsupported descriptor types, without pretending all poll-compatible descriptors support epoll.

Acceptance criteria:
- [ ] Shared readiness conformance cases run against both backends; backend-specific limitations are documented and return meaningful errors.
- [ ] Persistent kernel registrations update atomically from loop perspective; no integer-fd-only identity.
- [ ] Correct readiness masks, interruption, timeout and close/shutdown behavior; internal fd ownership via unique_fd.
- [ ] No edge-triggered defaults or io_uring dependency; choose backend explicitly through config and document selection.

### TV-09 — Implement coordinated Linux POSIX signal service using signalfd

**Phase:** Linux services · **Priority:** P0 · **Depends on:** TV-03, TV-05, TV-06

Provide a single explicit signal coordinator with subscribed ordinary asynchronous signals, Linux signalfd, and callbacks in the designated loop context. Define process/thread mask ownership before worker creation; prefer a fixed managed set for the initial implementation and reject unsupported requests.

Acceptance criteria:
- [ ] Managed asynchronous signals are validated; unsupported uncatchable or synchronous fault categories are excluded.
- [ ] Mask preparation, thread inheritance, ownership, teardown and pending-signal policy documented; restore the coordinating thread's prior mask on supported failure/shutdown paths.
- [ ] Use RAII descriptor and registration lifetimes, report setup/read failures, preserve a coherent policy on partial failure.
- [ ] No conventional async handler executing user callbacks; bounded draining, explicit subscription cancellation and no competing coordinators.
- [ ] Isolated-process tests cover mask preservation, receipt of ordinary shutdown signals, worker inheritance and clean shutdown.

### TV-10 — Implement eventfd wake-up and thread-safe task submission

**Phase:** Linux services · **Priority:** P0 · **Depends on:** TV-05, TV-06

Add an owned Linux eventfd wake-up source and a bounded cross-thread submission path. Only the owner thread mutates registrations or invokes user callbacks; other threads can post tasks and request stop. Define accepted-vs-rejected work and close ordering.

Acceptance criteria:
- [ ] Posting and stop requests reliably wake a blocked loop without periodic idle polling; no lost wake-ups in concurrent submissions.
- [ ] Queue bounded or explicitly configured; full/closed submission returns typed error, and work accepted during shutdown follows documented drain/discard policy.
- [ ] No user callbacks under internal synchronization; avoid lock-free algorithms unless measured need justifies them.
- [ ] Tests cover producer concurrency, wake coalescing, stop during idle wait, repeated stop and teardown; ThreadSanitizer job covers supported configurations.

### TV-11 — Add structured event-loop thread lifecycle with jthread and stop_token

**Phase:** Concurrency · **Priority:** P1 · **Depends on:** TV-09, TV-10

Provide a minimal optional event_loop_thread built around std::jthread/stop_token/stop_callback; do not implement a generic thread pool or job scheduler. Integrate wake-up, startup errors, owner-thread affinity and process signal setup.

Acceptance criteria:
- [ ] Explicit start, cooperative stop and join; request_stop wakes blocked wait, and startup failures are typed results.
- [ ] Ownership and shutdown order defined; no self-join or callbacks accessing destroyed state; multiple independent loops supported.
- [ ] Worker-created thread inherits managed signal mask when signal service configured; signal policy prepared before starting workers.
- [ ] Tests cover startup/stop/restart policy, idle shutdown, submission and independent loops; no generic thread management features added without a consumer.

### TV-12 — Measure latency and allocations; introduce bounded steady-state profile

**Phase:** Performance · **Priority:** P1 · **Depends on:** TV-07, TV-08, TV-10

Add benchmarks and allocation instrumentation before adding custom callable storage. Provide an explicitly bounded profile with startup capacity configuration and a documented permitted running-phase operation set. General-purpose mode may allocate; bounded mode may reject capacity growth and allocating callback admissions.

Acceptance criteria:
- [ ] Measure dispatch latency, timer jitter, wake-up latency, throughput and allocation counts on documented representative workloads; record platform and settings.
- [ ] Capacity limits and overflow behavior documented and tested; library-owned steady-state dispatch of pre-registered callbacks is verified allocation-free in the bounded profile.
- [ ] No PMR fallback allocation in strict profile; account for registration storage, ready batches, timer scheduling and task queue.
- [ ] Do not claim hard real-time or zero allocations inside user callbacks; only add bounded callback storage if measured requirements justify it.
- [ ] Publish repeatable benchmark instructions and compare poll/epoll; numerical latency targets agreed from consumer workloads before release claims.

### TV-13 — Complete runtime reliability and regression acceptance suite

**Phase:** Verification · **Priority:** P0 · **Depends on:** TV-07, TV-08, TV-09, TV-10, TV-11

Consolidate lifecycle, backend, signal, timer and shutdown coverage in a shared test suite. Convert prior review findings into behavioral regression requirements, not a compatibility burden. Add fault injection at OS call boundaries and stress tests for bounded cancellation and scheduling.

Acceptance criteria:
- [ ] Debug/release CI passes on supported toolchains; ASan/UBSan/LSan and applicable TSan checks complete without reported errors.
- [ ] Coverage includes ownership ordering, cancelled work, callback mutation, exceptional shutdown, signal-mask preservation, registration identity and write/error readiness.
- [ ] Fault paths and resource cleanup tested deterministically; time-based tests use injected clocks or explicit synchronization.
- [ ] Public-header self-containment and compile-time ownership/nodiscard expectations checked where practical; no flaky sleep-dependent tests.
- [ ] No open release-blocking reliability defect; any accepted limitation documented.

### TV-14 — Validate runtime against representative low-latency audio and I/O workloads

**Phase:** Integration · **Priority:** P1 · **Depends on:** TV-09, TV-11, TV-12, TV-13

Create a small standalone integration example/pilot representing periodic audio processing, borrowed device descriptors with read/write readiness, ordinary shutdown signals, and optional worker thread coordination. Validate real consumer integration separately from this public repository; do not import proprietary application code or dependencies.

Acceptance criteria:
- [ ] Standalone example demonstrates initialization, timers, borrowed descriptors, stop signaling and deterministic resource teardown using tinyevent or tv.
- [ ] Validate consumer needs for aggregate descriptor readiness/revents, scheduling accuracy, bounded work and ownership, without adding ALSA/RTP abstractions to the library.
- [ ] Document measured performance, integration limitations, migration sequence and release blockers; follow-up changes in downstream projects handled separately.
- [ ] No general-purpose object hierarchy, property system or signal/slot bus introduced solely for convenience.

### TV-15 — Document and package the minimal TinyEventLib 2.0 API

**Phase:** Release · **Priority:** P1 · **Depends on:** TV-12, TV-13, TV-14

Prepare the public README, API contracts, install/export configuration, examples and release checklist. Clearly describe the breaking change, supported Linux/C++23 configurations, operating modes and intentional omissions.

Acceptance criteria:
- [ ] Documentation explains ownership/cancellation, thread affinity, error handling, callback rules, signal policy and allocation guarantees; examples compile in CI.
- [ ] Installed CMake package exports tinyevent::tinyevent, public headers and explicit opt-in tv alias; tests/examples not required for downstream builds.
- [ ] All supported backend conformance and reliability gates pass; performance evidence published with limitations.
- [ ] No legacy Qt-compatible public headers or custom general-purpose framework code in the v2 release; historical version remains available in git.
- [ ] Release checklist records migration and known limitations; no release or tag created until maintainer approval.

### TV-16 — Assess future FreeRTOS portability (feasibility only; post-2.0)

**Phase:** Deferred / decision gate · **Priority:** P3 · **Depends on:** TV-15

Post-2.0 feasibility assessment only. Consider FreeRTOS as a future target without adding a port, emulating POSIX descriptors, or making FreeRTOS a v2 dependency. Validate that the core task, timer, registration and cancellation contracts can be separated from Linux-specific descriptor, signal, wake-up and thread adapters.

Acceptance criteria:
- [ ] Identify concrete target hardware, FreeRTOS version/port, compiler and C++ standard-library availability before choosing a design.
- [ ] Evaluate native task notifications/queues, timers or monotonic tick source, scheduling and wake-up semantics, allocation policy, and cancellation/lifetime limitations; no requirement for poll/epoll/signalfd or std::jthread on the RTOS.
- [ ] Document which core components are portable, which capabilities are Linux-only, and what adapter or build changes would be needed.
- [ ] Document feasibility, constraints, test strategy and maintenance cost; close with a recommendation or propose separately approved implementation work.
- [ ] No FreeRTOS implementation, dependency, build, or compatibility claim in 2.0; this investigation does not gate the release.

## 8. Decisions to resolve as implementation begins

1. Choose explicit factory/loop lifetime strategy with safe registration invalidation and nonthrowing cancellation.
2. Document supported compiler/standard-library combinations and minimum kernel baseline via actual CI and feature tests.
3. Decide callbacks' exception policy and what capacity/backpressure means in each operating profile.
4. Determine measurable latency/throughput targets with a representative consumer; benchmark before optimizing.
5. Decide whether a dedicated inline-owned callback wrapper or timerfd is actually warranted. Keep Linux platform capabilities separate from core contracts without adding FreeRTOS or other backends prematurely.

The plan intentionally omits general-purpose Qt-style features. It is a proposal for review, not a claim that v2 is implemented.