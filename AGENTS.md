# Working on TinyEventLib

Read [architecture](docs/architecture.md) and relevant
[contracts](docs/contracts.md) before changing runtime behavior. Follow
the [coding standard](docs/coding-standard.md).

- Public API: `include/tinyevent/`; implementation: `src/` and `src/linux/`.
  Keep `detail/` private; preserve `tinyevent`, explicit `tv` alias and
  `tinyevent::tinyevent`.
- `tests/runtime/` tests behavior; `tests/consumer/` tests packaging.
  `examples/` consists of independent applications; never register examples
  as tests or import test helpers into them.

## Invariants

- One loop owner; cross threads only through documented capabilities.
  Dispatch is non-reentrant; stop terminal.
- Cancellation is not detach. Successfully unwatch every subscription while
  its fd is open, or stop the loop, before closing/replacing it. Preserve
  callback retirement and stale identity rejection.
- Preserve partial readiness batches, wake/queue ordering, signal mask
  ownership, and worker join order. No user code under the queue mutex.
- Preserve bounded capacities, allocation scope and typed errors.

## Before submitting

Use [CONTRIBUTING.md](CONTRIBUTING.md) for build, lint, tests, sanitizers
and package commands. Add focused regressions for both backends where
applicable. Update affected contracts/examples; check links. Report skipped
validation. Keep changes scoped; default-branch merge and release require
maintainer approval.
