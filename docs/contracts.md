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

## Registration and cancellation

The public `registration` is a move-only, nodiscard scoped handle. The registry
owns the callback payload; the handle borrows an immutable-identity control
block via weak_ptr. A registration ID is a monotonic 64-bit token local to its
registry and is not reused within that registry lifetime. Zero is invalid; ID
exhaustion is reported rather than wrapping into old identities.

Explicit cancel of a live registration must execute on the registry's owner
thread. Cancel is idempotent for cancelled/expired handles, including after
registry shutdown or destruction. Move transfers the handle; replacing or
destroying a live handle logically cancels it. A handle destroyed on another
thread only marks the registration cancelled atomically; it does not mutate
the registry, call application code, unregister from the kernel, or wait for a
callback already claimed by the owner. Off-owner abandonment does not guarantee
prompt physical retirement or provide synchronization for destroying borrowed
callback targets. Use owner-thread cancellation/retirement and coordinate
resource teardown. Do not access a handle concurrently with moving/destroying
that same handle object.

Dispatch claims a live registration atomically before invoking its payload.
An abandonment racing with a successful claim cannot interrupt an in-flight
callback; subsequent claims are rejected. Explicit owner-thread cancellation
immediately prevents another claim, including within the same event batch.
Callback storage is retained until dispatch returns and the owner reaches a
safe retirement point. Registration during a callback is permitted when
capacity is available; newly registered callbacks are not implicitly appended
to the current ready batch. Nested dispatch and collection during active
dispatch are rejected.

Registry shutdown invalidates all registrations and rejects new admissions.
A callback may request shutdown; the registry retains the executing payload
until it returns. Destruction must follow coordinated owner shutdown and must
not race active registry operations. Destroying the registry recursively from
its callback is a fatal contract violation. Generation-equivalent monotonic
identity protects against stale ready notifications and descriptor reuse.
Cancelled registrations awaiting retirement occupy capacity until reclaimed.

The registry is an internal foundation, not a public event loop; the next
runtime ticket integrates it with readiness, timers, backend retirement,
dispatch budgets, and fail-stop callback-error policy.

## Event loop core (TV-05)

`event_loop::create(loop_config)` returns explicit unique ownership of a
noncopyable, nonmovable loop. The creating thread is the owner. State queries,
post, run, run_once, and stop reject non-owner threads without accessing
mutable dispatcher state. Destruction must not race any operation or take
place inside a callback; a wrong-thread destruction after synchronized
handoff is not a substitute for owner-thread stop.

- **ready:** accepts tasks and registrations; run/run_once can start.
- **running:** executes callbacks only on the owner thread; owner posting
  and registration remain permitted, but nested execution fails with
  reentrant_dispatch.
- **stopping:** a callback requested stop. No new work is accepted, and no
  further callbacks are dispatched after the active callback returns.
- **stopped:** terminal; stop is idempotent, admissions and execution are
  rejected. Queued but unexecuted tasks are discarded, outstanding
  registrations invalidated, and the backend shut down. A new loop is
  required to restart.

A backend or callback failure also stops the loop and returns the original
error to the caller of run/run_once. A successful run_once returns to ready
unless stop was requested. User callbacks never run inside the wait backend.

A turn retires cancelled registrations, obtains readiness with a monotonic
absolute deadline (or indefinite idle wait), then processes FIFO tasks,
readiness notifications, and due timers, in that order, and retires again.
Each category has an explicit nonzero count budget. Newly posted tasks are
ineligible until the next turn; a partially consumed readiness batch is
retained, so readiness is never lost merely because a budget was reached.
Cancelled/stale readiness tokens are skipped and count toward that category's
budget. Due one-shot timers are dispatched in deadline order, with equal
deadlines in admission order; they retire after their callback. A timer
admitted while a timer callback is running may become eligible within the
remaining timer budget. Backpressure is explicit: pending tasks have a
configured capacity, and readiness and timer registries each have a separate
configured registration capacity. Budgets limit callback counts, not callback
execution time or total CPU cycles. This is not a hard real-time guarantee.

run_once never requests a blocking wait. run does not request a blocking wait
when tasks, ready notifications, due timers, or stop are pending; its idle
wait has no periodic polling. It is intentionally not yet stoppable from a
different thread. The next readiness ticket replaces the task-only idle wait
with the Linux poll backend and exposes typed I/O watches. The internal
readiness and one-shot timer hooks validate common scheduling and retirement
without exposing provisional I/O or timer APIs. The timer ticket adds public
scheduling, an injectable clock, and recurring deadline policy. The later
eventfd ticket supplies the cross-thread wake path. The current queue,
registration map, deadline table, and ready batches may allocate; the bounded
steady-state profile will be measured and developed separately.
