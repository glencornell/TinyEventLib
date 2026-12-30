# API contracts

This is the behavioral reference for the installed public headers.
See the [user guide](api.md) for usage and [architecture](architecture.md)
for implementation.

## Results and callbacks

Recoverable operations return `[[nodiscard]] result<T>` (including void),
an alias for `std::expected<T, std::error_code>`. Library errors use stable
`runtime_errc` values; system errors preserve errno in the generic category.
Invalid inputs return errors, not invariant failures. Argument and
callable construction can throw before entry; within result-returning
operations recoverable allocation failure maps to `allocation_failed`.
Destructors never throw.

Tasks and registered callbacks own `std::move_only_function` callables;
empty callables are rejected. Referenced objects must outlive invocation.
A dispatched `std::bad_alloc` becomes `allocation_failed`; any other
user exception becomes `callback_failed`. Both fail-stop the loop; no user
exception escapes the dispatcher. Callbacks are cooperative, not forcibly
interrupted.

## Loop and dispatch

`event_loop::create(config)` returns unique ownership of a nonmovable
loop. The creator owns configuration, state queries, admissions, dispatch,
stop and live destruction. Owner-only operations reject foreign callers;
thread-affinity errors in result-returning APIs use `wrong_thread`;
destroying a live loop off-owner or recursively during dispatch terminates.
After a synchronized terminal stop a loop may be transferred for destruction.

| State | Meaning |
| --- | --- |
| ready | Accepts work; may run. |
| running | Owner executes callbacks; dynamic admissions allowed. Nested dispatch returns `reentrant_dispatch`. |
| stopping | Stop requested; no new work, active claim may finish. |
| stopped | Terminal. Stop is idempotent; execution/admission rejected, unclaimed tasks discarded, registrations invalidated, backend closed. |

`run()` waits for work and returns at stop or failure; `run_once()` never
blocks in the backend and returns to ready unless stopped. Backend or
callback failure returns the original runtime error and stops. Stop before
first dispatch is observed without waiting.

Each turn retires cancelled work, waits if nothing is runnable, dispatches
FIFO tasks, readiness and due timers in that order, then retires again.
Nonzero per-category budgets limit counts, not duration. Tasks arriving
during a task batch wait for the next turn. Unconsumed readiness is retained;
stale/cancelled reports count toward the budget. Tasks and each registration
category have independent configured capacities. Cancelled but unretired
registrations occupy capacity. No idle polling; kernel waits use absolute
monotonic deadlines, round up to milliseconds, cap long waits and retry
EINTR against the remaining deadline.

## Descriptor ownership and registrations

`unique_fd::adopt(fd)` takes exclusive ownership only on success, checks
liveness without changing flags and retries interrupted F_GETFD. Move
transfers ownership; `release()` returns it to the caller, `reset()`
closes and reports errors. Linux close is never retried (even EINTR);
the owner becomes empty on failure. Destruction/move assignment cannot
report close errors. `borrowed_fd` is only a number; -1 is empty and a
nonnegative number is not proof of liveness.

`registration` is a move-only scoped handle. Moving transfers it;
destruction/replacement requests cancellation. Registry-local monotonic
64-bit IDs never wrap/reuse (zero invalid). Live explicit `cancel()` is
owner-affine; cancelled/expired handles cancel idempotently on any thread.
The handle does not keep its registry or fd alive.

Cancellation prevents new claims immediately, even within an existing
batch, but cannot interrupt a claimed callback. Off-owner handle
destruction only marks cancellation, not physical retirement or
synchronization. Payload storage survives active invocation until safe
retirement. Do not mutate/destroy a handle concurrently with its use.
Admissions during callbacks do not append to an existing ready batch.

### Descriptor readiness

`watch` borrows an open descriptor without changing flags. It rejects
invalid numbers, empty callbacks and unknown/report-only interest bits;
failure consumes no registration slot. Multiple watches of one fd are
independent; ordering across registrations is unspecified. Use readable,
writable, priority or none as interests. Applicable error, hangup and
invalid reports arrive regardless of interests and may coexist with
readability. Poll reports invalid as POLLNVAL.

Both backends are level-triggered: readiness repeats until drained,
interest changed or detached. Epoll may reject descriptor types accepted
by poll (e.g. regular files); errors are explicit, with no fallback.
Epoll cannot reliably detect an fd closed behind the loop.

`update_watch` keeps identity but discards outstanding reports for that
registration on success. Both reject malformed, foreign and non-readiness
handles; update requires a live registration, whereas unwatch also accepts
a cancelled record still owned by the registry. Unwatch is allowed during
stopping, before backend shutdown, but rejected after stop. Owner-thread `unwatch`
synchronously removes kernel interest, prevents future claims and preserves
the executing callback until safe retirement. Failed changes preserve
logical state; retirement failure fails the loop.

**Before closing or replacing a borrowed fd, successfully unwatch every
subscription while the fd is open, or stop the loop.** A cancelled/dropped
handle does not detach synchronously. Never close concurrently with a wait.
The loop never closes borrowed fds.

## Timers

`schedule_at`, `schedule_after` and `schedule_every` return scoped
registrations. Use `steady_clock`; past absolute and nonpositive one-shot
delays are eligible at the next timer phase, not inline. One-shots retire
after invocation; periodic intervals must be positive and first fire after
one interval. Restart by cancelling and scheduling a new timer.

Native durations are exact; other chrono durations use checked conversion
at platform long-double precision, rounding up to a native tick. NaN and
nonpositive recurring intervals are invalid; non-finite or unrepresentable
deadlines/durations return `deadline_overflow`, including overflow on
periodic reschedule (fail-stop).

Timers run in deadline order (equal deadlines in insertion order). Due
eligibility is snapshotted after tasks/readiness; newly admitted due timers
may consume remaining timer budget. Periodic timers preserve original
phase, advancing to the first scheduled deadline strictly after callback
completion: missed periods coalesce, not catch up. No deadline guarantee.

## Submission and worker threads

Copy `submission_handle` from the owner; it is a weak capability safe
after loop destruction. Use independent copies; do not mutate a handle
concurrently. `post` accepts owned tasks in FIFO publication order;
`capacity_exhausted` may include nodes leased to concurrent producers.
Acceptance is not completion. Stop closes admission immediately, wakes
the wait and discards unclaimed work. A racing claimed callback may finish.
Dead/stopped senders reject post with `stopped`; repeat stop is idempotent.
State queries report the owner-observed state.

A failed post wake rolls admission back; failed stop wake is returned but
the stop flag remains set. Retry if appropriate; a broken wake channel
cannot guarantee waking an indefinite wait.

`event_loop_thread::start(config, initializer)` starts one owner thread
and waits for successful loop creation and optional initialization
before publishing its sender. The initializer receives an owner-local
reference; leave the loop ready, do not dispatch or publish that reference.
Startup failure joins the worker and preserves the returned error;
exception mapping follows callbacks. Thread creation errors retain their
system code. Initializer captures survive loop teardown and are destroyed
before join returns; keep borrowed targets alive, but do not store a
service requiring earlier destruction in the initializer closure.

Only the starting/controller thread may request stop, join or destroy
a joinable wrapper; other workers use senders. Owner-control violations
return `wrong_thread`; wrong-thread destruction terminates. Join does
not stop implicitly, returns the actual terminal run result and is
repeatable. Destruction requests stop and joins, potentially waiting for
callbacks. Create a new worker to restart.

## Signals

Create one `signal_service` on a ready owner loop with a nonempty fixed
set of distinct SIGINT, SIGTERM, SIGHUP, SIGQUIT, SIGUSR1, SIGUSR2.
No asynchronous handler is installed. Create before starting participating workers so they inherit the blocked
mask; coordinate existing threads yourself.
Do not independently change the owner's mask during service lifetime.

Subscriptions return registrations; callbacks run on the owner, with
configured capacity and signal-record budget. Ordinary signals may
coalesce. New subscriptions begin with the next signal record; cancellation
and stop prevent further claims. The service does not consume another
thread's thread-directed pending signals. Subscription payloads remain
until close, even after stop.

The loop must outlive its service. Quiesce signal producers, stop/join
workers and `close()` on the coordinating owner outside dispatch. Close
detaches the watch, closes the descriptor, invalidates subscriptions and
restores the original mask; setup failures also roll back. Failed detach
retains ownership: stop the loop and retry. Pending signals retain normal
POSIX disposition when the mask is restored; they are not discarded.
Destruction terminates on violated teardown or unreportable cleanup
failure rather than silently leaking the mask.

## Bounded profile

`runtime_profile::general` (default) allows dynamic registrations.
`bounded` permanently seals registration topology at first dispatch,
including later ready states. Set capacities and register watches, timers,
signals and subscriptions during setup (worker initializer if applicable).
New registrations after sealing return `unsupported_operation`.
Posting, interest updates, cancellation, detach, eligible service close
and stop remain supported. No unseal; recreate the loop to change topology.

Both profiles preallocate task nodes; bounded additionally reserves wait
and ready buffers and reuses periodic timer nodes and signal snapshots.
Registration records/callbacks allocate as admitted during setup. Normal
sealed library-owned dispatch and preconstructed task submission reuse
storage without new allocation; this is not a guarantee about constructing,
moving or destroying user callables, user code, exceptions, C/kernel
allocation, deallocation, mutex contention or scheduling latency. No
hard real-time guarantee.
