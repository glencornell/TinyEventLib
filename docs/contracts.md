# TinyEventLib v2 API contracts

## Result and error handling

Recoverable operations return `[[nodiscard]] result<T>` (including
`result<void>`), defined as `std::expected<T, std::error_code>`.
Callers check success before accessing the value. No runtime diagnostic must
require parsing text or be emitted unconditionally.

Library failures use `runtime_errc`, a scoped enumeration with stable assigned
values. OS failures retain the saved errno in the generic error category. Capture
errno immediately after a failed syscall, before cleanup or logging. An
operation must not return success for an unsupported flag or failed syscall.

Expected does not make every operation non-throwing: construction of an argument
or callable can fail before the API enters. Within operations returning result,
recoverable allocation failures map to allocation_failed. Destructors never
throw. Invariants are programmer errors: assert in development and terminate
rather than continue using corrupt internal state if an invariant is violated
in a release build. Invalid public input is not an internal invariant failure.

## Callback policy

Persistent callbacks own their callable via std::move_only_function. They may
contain move-only captures; registration and task admission reject empty
callables. Callback construction can allocate and is not a real-time guarantee.
Borrowed objects captured by reference or pointer must outlive invocation.
A registration owns its callback, not implicitly every object referenced by it.

The dispatcher calls application callbacks at a controlled boundary. A thrown
std::bad_alloc maps to allocation_failed; any other thrown exception maps to
callback_failed. The proposed loop policy is fail-stop: finish safe retirement
of active callback state and return that error from run/run_once rather than
continue dispatching further application callbacks. The loop ticket implements
and tests the full state transition. No exception unwinds through dispatcher
internals.

Cancellation is an explicit operation, not an exception. Once effective,
cancellation prevents future invocation; an already executing callback cannot
be interrupted forcibly. The registration ticket defines ownership, thread
affinity, and destruction ordering. The loop ticket defines stop/queue policy.

## API conventions

Use [[nodiscard]] on operations returning meaningful results and scoped
registration handles; explicit conversions for borrowed/owned resources;
const and noexcept where true. Public methods never silently transfer ownership.
Prefer values or exclusive RAII ownership, borrowing only with a stated
lifetime. Shared lifetime control is used only when needed, not as a universal
ownership default.

## Linux descriptor ownership

`<tinyevent/linux/unique_fd.hpp>` deliberately isolates the Linux descriptor
capability from portable task and result headers.

- An empty owner or borrower has native descriptor -1. A nonnegative number
  describes a handle, not a proof of kernel liveness.
- unique_fd::adopt accepts exclusive ownership of an already-open descriptor,
  checks that it exists without altering flags, and reports failure without
  taking ownership. The caller must not subsequently close the descriptor or
  give it to a second owner. Duplication, where needed, creates a new descriptor.
- The owner is move-only. Move transfers the descriptor; replacing an owner
  closes its previous descriptor. release transfers the native descriptor and
  responsibility for closing it to the caller. reset closes explicitly and
  returns the result.
- borrowed_fd never closes or modifies an fd; its provider must keep the
  underlying descriptor alive, and cancel/unregister any watches before closing
  it. Descriptor numbers may be reused; readiness identity is separate.
- On Linux close is issued once, never retried after EINTR; the owner becomes
  empty even if close reports an error. Destruction and move assignment cannot
  return a close error; users requiring that result must explicitly reset prior
  to destruction/replacement. No destructor throws or logs unconditionally.
- Internal runtime factories (wake-up, signal and backend descriptors) must use
  atomic close-on-exec/nonblocking creation options as applicable. Adoption
  itself must not reconfigure consumer-owned or borrowed descriptors.
