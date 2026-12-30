# TinyEventLib release checklist

This document describes release gates; it is not authorization to
publish a release. **A maintainer must approve the release and its exact
revision before a tag or GitHub release is created.**

## Scope

The supported interface is the installed C++23 header set and CMake target.
Linux is the only implementation platform. Poll is the default reference
backend; epoll is selectable. No io_uring, GUI/application framework,
object/property/event bus, ALSA/RTP abstractions, coroutine executor or
FreeRTOS implementation is included. FreeRTOS feasibility is a separate
future investigation ([#17](https://github.com/glencornell/TinyEventLib/issues/17)).

## Verification to complete before release approval

Use the issue tracker and successful CI run **on the candidate revision**
as evidence (do not infer approval from a prior green revision).

- [ ] All release-blocking issues resolved, with evidence and limitations.
- [ ] [coding standard](coding-standard.md) and Clang-Tidy style gate pass.
- [ ] GCC 14/libstdc++ 14 and Clang 19/libstdc++ 14: Debug and Release,
  warnings-as-errors, full poll/epoll conformance, public-header and
  nodiscard checks, deterministic reliability/failure regression tests.
- [ ] ASan/UBSan/LSan on both compilers, Clang TSan, no reported errors,
  with sanitizer error-halting enabled. Development-only instrumented
  builds do not produce a normal installed package.
- [ ] All runnable examples build and run on poll and epoll; audio pilot also
  runs with the structured worker in each CI profile.
- [ ] Library-only static/shared installations for both compilers:
  install, relocate, CMake `find_package(TinyEventLib 2 CONFIG REQUIRED)`,
  exact-version smoke, consumers and installed examples compile and run on both backends,
  explicit alias and canonical header checks, and source-embedded consumer.
  Shared Release conformance also passes; the static-only syscall-wrap
  fault-injection test is intentionally not part of shared builds.
- [ ] Inspect release tree and installed files: only supported headers
  and required template support, no legacy frameworks or developer
  binaries; correct MIT notice/license, relocatable CMake config and
  transitive C++23/thread dependency.
- [ ] Documentation links and example commands verified; review [architecture](architecture.md),
  [contributor](../CONTRIBUTING.md) and [agent](../AGENTS.md) guides.
- [ ] Review [API contracts](contracts.md), [API guide](api.md),
  [reliability](reliability.md), [performance](performance.md) and
  [audio/I/O integration](audio-io-integration.md); no known unresolved
  release-blocking runtime defect or undocumented limitation.
- [ ] Maintainer reviews exact candidate revision, confirms support scope,
  accepts documented limitations and authorizes release/tag publication.

Once approved, the maintainer can select the release revision, verify CI
again for that exact commit, publish release notes and the intended
versioned tag/release, and decide whether/how to update the default branch.
No release is implied by the version in CMake metadata.

## Known constraints and adoption gates

- Runtime callbacks are cooperative, owner-thread dispatched and bounded
  by count, not execution time. Stop does not guarantee drain, forcibly
  interrupt a running callback or repair an irrecoverably broken kernel
  wake channel. Foreign-thread destruction of a live loop and certain
  violated lifetime contracts fail fast.
- Borrowed fds require explicit synchronized detach before close/replace.
  Epoll differs from poll for descriptor types it does not support.
  Readiness is per registration; multi-descriptor native decoding remains
  a consumer responsibility.
- Signals require correct process-wide mask coordination; ordinary
  signals can coalesce, and pending signals retain POSIX meaning. A
  single service owns the coordinated set. Other libraries/threads must
  respect the mask and shutdown ordering.
- Zero counted C++ new requests were observed during the supported sealed
  bounded-path experiments, not every user operation or kernel call.
  Setup, callable construction, user logic and other allocators can
  allocate; retirement can deallocate.
- Timer wake rounding and shared-host scheduling produced outliers
  exceeding the synthetic 5 ms audio period. No hard real-time or
  guaranteed jitter/latency claim is made. A true consumer must establish
  a target SLO, measure actual devices/transport and decide on timing
  policy, backpressure and shutdown behavior.
- `trx3` was reviewed read-only. Its actual ALSA descriptor array,
  nonblocking I/O, partial transfers/XRUN, pacing, third-party callback,
  recording drain and shutdown migration remain downstream adoption
  requirements, not claims established by the pilot. No downstream
  application was modified.
- Supported configurations are the documented Linux toolchains and
  standard-library ABI. Other architectures/toolchains may work if the
  feature probe passes, but are not validated here. Rebuild consumers
  with compatible toolchains; no cross-toolchain binary portability claim.

These constraints are intentional or explicitly measured. If a release
review identifies a blocking defect, open/fix a focused issue and rerun
the affected gates before approval.
