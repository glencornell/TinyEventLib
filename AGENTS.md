# TinyEventLib agent guide

Use this file from a source checkout. Prefer the existing library contracts
and small C++23 changes to speculative abstractions.

## Repository map

- `include/tinyevent/`: supported headers; `detail/` is implementation-only,
  including the timer-template support header installed with the API.
- `src/`: runtime, registry integration, timer scheduling, structured threads;
  `src/linux/`: Linux poll/epoll, descriptor and signal implementation.
- `tests/runtime/`: dependency-free conformance and regression tests;
  `tests/support/`: test-only allocation/syscall probes;
  `tests/consumer/`: installed and source-embedded package smoke tests.
- `examples/`, `benchmarks/`: runnable API demonstrations and measured
  evidence; not public library dependencies.
- `cmake/`, `.github/workflows/ci.yml`, `tools/`: build, install, CI and lint.
- [Architecture](docs/architecture.md), [contracts](docs/contracts.md),
  [coding standard](docs/coding-standard.md), [contributor guide](CONTRIBUTING.md):
  authoritative design, behavior and validation guidance.

## Invariants

- Preserve the canonical `tinyevent` namespace, explicit `tv` alias,
  installed include paths and `tinyevent::tinyevent` CMake target.
- One loop owner: only documented sender operations are cross-thread safe;
  dispatch is non-reentrant, stop terminal and callbacks cooperative.
- Logical cancellation is not fd detachment or synchronization. Never close
  borrowed descriptors before owner-thread unwatch or terminal stop.
- Keep callback payloads alive until safe retirement; reject stale identity,
  preserve partial ready batches and do not invoke user code under queue locks.
- Preserve wake-descriptor ownership order, signal mask coordination and
  controller/worker join ordering. Do not broaden the supported signal set,
  ownership rules or Linux platform scope inadvertently.
- Preserve bounded capacities, sealed topology, allocation scope and typed
  errors. Do not promise hard real-time timing, implement io_uring, or add
  speculative FreeRTOS abstractions without a separate approved design.

## Checklist before submitting changes

- [ ] Read relevant contracts and headers; use the coding standard (explicit
  trailing return types, RAII, checked `[[nodiscard]]` results).
- [ ] Configure/build/test in a clean directory:
  `cmake -S . -B build -DCMAKE_CXX_COMPILER=g++-14 -DTINYEVENT_WARNINGS_AS_ERRORS=ON`,
  `cmake --build build --parallel`,
  `ctest --test-dir build --output-on-failure`.
- [ ] Run focused poll/epoll regressions plus applicable sanitizers, style and
  packaging checks using the [contributor guide](CONTRIBUTING.md).
- [ ] Update examples and affected contracts; run
  `python3 tools/check-docs.py`. State any validation that could not run.
- [ ] Keep commits focused; do not merge into the default branch or publish
  releases without maintainer approval.
