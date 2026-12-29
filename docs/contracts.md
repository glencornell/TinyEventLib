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
callback_failed. The loop policy is fail-stop: finish safe retirement
of active callback state and return that error from run/run_once rather than
continue dispatching further application callbacks. The regression suite tests the full state transition. No exception unwinds through dispatcher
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
  checks that it exists without altering flags (retrying interrupted F_GETFD),
  and reports failure without taking ownership. The caller must not subsequently close the descriptor or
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
mutable dispatcher state. Destruction must not race any operation.
Destroy a live loop only on its owner thread; destroying it from another
thread or recursively inside dispatch terminates rather than releasing
owner-affine callback resources on the wrong thread. A terminally stopped
loop may be transferred for destruction after a synchronized handoff.
Such a handoff is not a substitute for owner-thread stop.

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
wait has no periodic polling. The separate sender capability supports
cross-thread post and stop requests. Linux poll is the default wait
implementation; epoll is explicitly selectable. Public descriptor watches,
timers and signal delivery share one owner-thread scheduling path. Task queue
storage is reserved at loop creation. Registration and ready-batch growth in
general mode may allocate; see the bounded profile below.


## Linux descriptor readiness (TV-06)

`event_loop::watch(borrowed_fd, io_events, io_callback)` returns a scoped
registration, and `update_watch(registration, io_events)` changes its interests
without replacing its identity. Both are owner-thread operations. A handle
must match the actual registry control block, not merely a numeric token;
foreign, cancelled, timer, and empty handles are rejected. Empty callbacks,
invalid fd numbers and unknown/output-only interest bits fail; the backend
also checks that the fd is open via F_GETFD, preserving the original errno.
A failed registration rolls back the unpublished record and consumes no
registration capacity.

Request readable, writable, and priority in any combination (or none).
Always receive applicable error, hangup and invalid notifications regardless
of requested interests. Readability may coexist with hangup or error; the
consumer decides whether to drain available data or cancel. Invalid indicates
POLLNVAL, usually a violated borrow lifetime. Cancel an invalid or terminal
watch once handled to avoid repeatedly dispatching level-triggered readiness.
A callback may examine the complete typed mask; independent device/group
descriptor identities can be captured by separate callbacks.

Repeated watches of the same fd number are independent subscriptions, each
with its own registration ID and interest mask. poll uses one entry per
subscription, including duplicates; epoll aggregates interests at the
kernel descriptor level and distributes reports
to individual tokens. No ordering across distinct subscriptions is promised.
A successful interest change drops any undispatched snapshot for that token;
the next wait observes its new interests. Cancellation prevents all future
claims, including buffered notifications. Repeated nonblocking turns report
level-triggered readiness until the application drains it, changes interest,
or cancels. Borrowed descriptors are not closed and their status/descriptor
flags are not modified. Use owner-thread unwatch for every subscription
before closing or replacing a watched fd (or stop the loop first).
Logical cancellation alone defers physical retirement. Do not close
concurrently with a wait. Off-owner
abandonment does not synchronize borrowed descriptor teardown.

The backend receives absolute steady-clock deadlines; an absent deadline
blocks indefinitely, an expired deadline uses a zero timeout. Millisecond
conversion rounds up rather than truncates and caps individual waits at
INT_MAX, continuing if a distant deadline is not yet reached. EINTR retries
with the remaining deadline (or yields when expired); other syscall failures
preserve errno and stop the loop. Kernel waiting never executes application
callbacks. Poll snapshots descriptor and identity arrays into reusable
storage; epoll reuses its native event buffer. The loop reuses its ready
batch. General mode can grow these buffers on demand; bounded mode reserves
their maximum capacity at startup. Both backends include a private eventfd
wake source independent of user registration capacity.


## Monotonic timers (TV-07)

The owner-thread API exposes `schedule_at(steady_clock::time_point, task)`,
`schedule_after(duration, task)` and `schedule_every(duration, task)`.
Every admission returns a scoped registration; retain it for the desired
lifetime. Cancellation stops future claims, including due work in the current
turn. One-shot timers retire after their callback. A periodic timer retains
the same ID and callback until cancellation, shutdown or failure.
Restart means cancel and admit a new timer, with a fresh identity and phase,
rather than mutating a timer object in place. There is no self-deletion API.

Absolute one-shot deadlines in the past and zero/negative relative delays
are eligible at the next timer dispatch phase, never called inline.
A recurring interval must be strictly positive; its first expiry is now plus
the interval. Native steady-clock durations are represented exactly. Other
chrono units are converted using wide floating arithmetic and rounded up to
a representable native tick; conversion precision is that of the platform's
long double. Nonpositive periodic intervals and NaN are invalid arguments.
Non-finite or out-of-range durations/deadlines and arithmetic that cannot
represent a future deadline return deadline_overflow. This includes overflow
at a later periodic reschedule, which terminates the loop through the
ordinary fail-stop policy. Input durations are checked before narrowing.

The timer table is ordered by absolute deadlines; equivalent deadlines are
visited in insertion order into the table. Cancelled entries are removed
before the next backend wait. Due eligibility is based on a steady-clock
snapshot taken after the task and readiness stages. The timer count budget
applies to the entire due stage. A newly admitted timer due by that snapshot
may fill remaining budget, but an arbitrary number of new immediate timers
cannot monopolize the loop.

Periodic scheduling is phase-preserving and coalesces missed intervals:
a timer first due at D with period P is advanced after callback completion
to the first D + n*P strictly later than the completion time. A late timer
fires once, not once for each period it missed. The recurrence calculation
uses nonnegative unsigned elapsed ticks and remainder arithmetic with
checked final addition, even across the signed clock's range. Periodic
rescheduling reuses the existing deadline-table node; callback storage is
retained rather than rebuilt. New timer admissions can allocate; bounded
mode admits timers only during setup and reuses existing periodic nodes
during dispatch. Cancellation can release previously allocated storage.
No hard real-time claim is made. Timers share the backend's absolute wait deadline; no timerfd
is needed for this implementation. A private injectable monotonic clock and
fake backend make scheduling tests deterministic. Real poll integration is
also exercised with a one-shot deadline.


## Persistent epoll backend (TV-08)

Select `loop_config::backend = backend_kind::epoll`; poll remains the default
reference backend. Each epoll instance owns its EPOLL_CLOEXEC descriptor with
unique_fd. Watched descriptors remain borrowed. Level-triggered readable,
writable, priority, error and hangup semantics follow the common contract.
The kernel interest is the union of a descriptor group's independent logical
subscriptions. Readiness is filtered back to each subscription, including
unrequested terminal events. Kernel event data contains a monotonically
assigned group token, never a raw fd number or dangling pointer. Updates
and removals apply the epoll_ctl change first (or roll back the logical
change on failure). The group identity survives interest updates but a new
group gets a new token. No edge-triggered or io_uring mode is provided.

epoll cannot watch some poll-compatible file types (for example regular
files or /dev/null); epoll_ctl EPERM is returned explicitly, with no
implicit poll fallback. Unlike poll it cannot reliably report an invalid
borrowed fd closed behind its back. Call `unwatch(handle)` for **every**
watch on a descriptor before closing or replacing it, while the descriptor
is still open, or stop the loop first. This synchronous detach operation
preserves an executing callback's storage and cancels future claims. Merely
cancelling or dropping a registration defers kernel retirement to a safe
dispatch point; it does not authorize closing the fd immediately. A
retirement kernel error is observable and fails the loop rather than
silently retaining a stale kernel subscription. As before, the application
must not close a borrowed descriptor concurrently with the loop.

## Coordinated Linux signals (TV-09)

Include `tinyevent/linux/signal_service.hpp`. Create exactly one
`signal_service` on a ready event loop's owner thread, passing a nonempty
fixed set selected from SIGINT, SIGTERM, SIGHUP, SIGQUIT, SIGUSR1, SIGUSR2.
Duplicate or unsupported signals (including SIGKILL/SIGSTOP, synchronous
faults, real-time and other categories) are rejected. No conventional async
signal handler is installed. A process-wide reservation prevents competing
coordinators in this library.

Create before spawning workers so POSIX mask inheritance blocks the managed
set there as well. All other application threads that may receive a managed
signal must be coordinated by the application; this service cannot change
the masks of already-running threads. The owner must not independently
change its mask during service lifetime. Subscribe only to the fixed set;
each subscription has a scoped registration and a stable identity.
Callbacks execute on the designated loop owner, with a configurable
signal-record drain budget and bounded subscription capacity. Ordinary
POSIX signals may coalesce in the kernel; they are not a reliable per-send
message queue. A subscription added during delivery becomes eligible on the
next signal record; cancelled subscriptions are skipped. A callback may
stop the loop; remaining delivery ceases after the current callback.

The service owns a nonblocking close-on-exec signalfd and a private loop
watch. Kernel read and setup failures retain typed errors; application
callback failures obey the normal fail-stop policy. Subscription callbacks
are retained until service close, even if the loop has stopped, and no
longer dispatch after loop stop. The loop must outlive the service.
Stop/join all participating workers and quiesce signal producers before
closing on the coordinating thread outside dispatch. Explicit close
synchronously unregisters the watch (or uses the already-stopped backend),
closes the descriptor, invalidates subscriptions and restores the exact
previous mask, also on supported setup failures. If unregister fails,
ownership is retained so the caller can stop the loop and retry close.
Destruction is RAII on the owner but terminates rather than silently
leaking a mask on a violated teardown contract or unreportable cleanup
failure. Prefer checking explicit close. Pending managed signals are NOT
discarded by teardown; if previously unblocked they may take their normal
POSIX disposition on mask restoration. The application must arrange
quiescence or a suitable prior disposition/mask before close. The service
neither installs handlers nor attempts to consume another thread's
thread-directed pending signals.


## Cross-thread submission and wake-up (TV-10)

`event_loop::sender()` returns a copyable `submission_handle`, backed by a
weak reference to the shared submission state. A previously obtained handle
can be used by a worker without accessing or retaining the loop itself and
can safely outlive it. Use independent handle copies; concurrent mutation of
the same handle object is not supported. The original loop post/stop,
registration and run methods remain owner-thread operations. The sender
offers `post(task)` and `request_stop()`; a dead or stopped sender rejects
post with stopped, and repeated stop requests succeed idempotently.

A single bounded FIFO and mutex serialize admission and stop. Queue capacity
counts preallocated task nodes, including any temporarily leased by an
in-flight producer or claim operation. A competing producer may observe
capacity_exhausted while another producer is preparing a node; it may retry.
Publication under the mutex defines FIFO acceptance order. An accepted post
becomes one queued callback, never inline execution, and can still be
discarded by terminal stop or fail-stop.
An empty callback, exhausted capacity, stopping or closed admission returns
the corresponding typed error. A successful stop request closes admission
immediately under the mutex; the owner observes the request before dispatch
claims (including individual signal callbacks), finishes any work already
claimed and discards the remaining queue. A racing request may occur just
after the owner's claim check, in which case that callback is allowed to
finish. State queries describe the owner-observed loop state. There is no
guarantee of interrupting a blocking application callback. A terminal stop
before first run is observed without blocking.

The state owns an EFD_NONBLOCK | EFD_CLOEXEC eventfd; both poll and epoll
monitor it as a private wake source and do not count it against user watch
capacity. An empty-to-nonempty transition writes a wake; a stop request also
writes. EINTR is retried, and EAGAIN on write denotes a wake already
pending. A failed wake on post rolls the admission back; stop wake failures
are returned and the stop flag remains set. The owner checks pending work
before waiting, drains eventfd before claiming a bounded task snapshot,
and never waits while a prior readiness batch or runnable work is pending.
A producer racing the decision to wait either observes a nonempty queue or
writes a wake. There is no fixed-period polling or additional worker thread.

No application callback or callable move/destruction executes under the
queue mutex. A free list of empty task nodes is allocated at loop creation
in both profiles; nodes are leased, populated outside the mutex and spliced
into the FIFO on admission. Claim detaches a node before moving its callable,
then recycles the empty node before invoking the callback. Shutdown detaches
unclaimed entries and free nodes before releasing them. Admission closes
first, the loop shuts down its backend, and only then is eventfd closed
under the same mutex used for producer writes. Partial setup likewise
destroys the backend before releasing the wake descriptor it borrowed. An in-flight sender operation
retains only its shared submission state and leased node, not a raw loop
pointer; if stop races publication the submission is rejected. The queue
does not grow at runtime, but construction/move/destruction of a user-supplied
callable can itself allocate.
CI includes a dedicated Clang ThreadSanitizer profile in addition to
Debug, Release and ASan/UBSan for both compilers.

## Structured loop threads (TV-11)

Include `tinyevent/event_loop_thread.hpp`. The optional
`event_loop_thread::start(config, initializer)` returns a
`result<std::unique_ptr<event_loop_thread>>`; the controller starts one
`std::jthread` that constructs and destroys its own event loop on that
thread. Start waits until loop creation and optional move-only initialization
are complete. Initialize receives an owner-local `event_loop&` for
registering watches and timers, installing callbacks and posting initial
tasks. It must leave the loop ready, return promptly, never enter dispatch
or publish that reference to another thread. An initializer's returned
error is preserved; allocation failures map to allocation_failed and
other thrown initializer exceptions to callback_failed. Failed startup
joins the worker before returning and publishes no handle. Thread creation
errors preserve their system error code.

The worker owns normal dispatch. Copy its `sender()` capability to
producers, rather than sharing the loop or wrapper itself. The initializer
closure (including move-only captured state) remains alive through loop
teardown and is destroyed before join returns. Retain scoped registrations
and borrowed descriptor owners in suitably long-lived state; do not
retain a service whose contract requires destruction before the loop in
that closure. Never let callbacks borrow external state that will die
before the worker has joined.

The starting thread is the controller and the only thread allowed to call
`request_stop()` or `join()`; other threads use the submission handle
to request stop. Violations return wrong_thread, including self-join.
`request_stop()` closes admission and wakes the blocked backend via the
existing eventfd-backed sender, reports its typed result and requests the
jthread stop token. A stop callback bridges a jthread's cooperative stop
(including RAII destruction) to the same wake path. Stop remains terminal;
the already-claimed callback may finish, queued unclaimed work is
discarded. `join()` does not implicitly request stop; it waits for
teardown and returns the actual run result, including callback or backend
failures. Repeated joins return that same result. Destroy the wrapper
on the controller; its jthread destructor requests stop and joins if
necessary. A joinable wrapper destroyed on another thread terminates
rather than detaching or self-joining. Destruction and join may block
until an application callback returns; no forced cancellation is attempted.
Start again with a new wrapper, not by reviving a stopped loop.

When using coordinated Linux signals, create the signal service on its
designated coordinating owner **before** starting any loop threads so
they inherit the managed signal mask. Stop and join all such threads
before closing that service and restoring the mask. The wrapper
does not independently mutate process signal configuration or create a
signal service, a thread pool, or a general job scheduler.

Example (using the canonical namespace):

```cpp
auto worker = tinyevent::event_loop_thread::start(
    {.backend = tinyevent::backend_kind::epoll});
if (!worker) {
    return std::unexpected(worker.error());
}
auto sender = (*worker)->sender();
// Other threads may retain copies of sender and submit tasks.
if (auto stopped = (*worker)->request_stop(); !stopped) {
    return stopped;
}
return (*worker)->join();
```

## Bounded steady-state profile (TV-12)

Select `loop_config::profile = runtime_profile::bounded` with either
`backend_kind::poll` or `backend_kind::epoll`. The default general profile
still permits dynamic registration. Bounded mode has a setup phase, then
**permanently seals new registration admission at the first `run()` or
`run_once()`**, including subsequent ready states between nonblocking turns.
A worker loop's initializer is its setup phase. Construct owned callback
objects and register watches, one-shot/periodic timers, and optional signal
service/subscriptions during setup. Once sealed, an otherwise admissible
new watch, schedule, signal service or subscription returns
`runtime_errc::unsupported_operation`; it is not deferred or silently
allocated. Interest changes, scoped cancellation, unwatch, eligible signal
service close, and terminal stop remain supported. No reset/unseal operation
exists. Create a new loop to reconfigure registration topology.

| Storage | Setup | Sealed phase |
| --- | --- | --- |
| Task FIFO | Exactly task_capacity empty list nodes allocated at creation (both profiles) | Lease/splice/recycle; no growth |
| Readiness and timer registries | At most registration_capacity live/retiring map records per category; each owns a control block and callable | Find, dispatch, cancel, retire; no new records |
| Timer deadlines | One map node per admitted timer | Extract/reinsert existing periodic node; erase one-shots and cancelled timers |
| Poll native arrays | Reserve registration_capacity + 1 entries (private wake included) | Reuse snapshots |
| Epoll native array | Reserve registration_capacity + 1 entries | Reuse kernel event buffer and existing descriptor-group maps |
| Ready batch | Reserve registration_capacity entries | Retain partial batches; at most one notification per subscription per kernel wait |
| Signal snapshot | Reserve subscription_capacity entries when service is created | Reuse snapshot; no new subscriptions |

Capacity overflow during setup returns capacity_exhausted; a failed
allocation returns allocation_failed. Cancelled records may occupy capacity
until normal retirement. Task capacity exhaustion can occur in either phase
and is ordinary backpressure. Bounded setup uses standard containers and
normal allocations; no PMR arena, fallback allocator, or custom callable
storage is introduced. Not all registry slots are allocated up front:
records and callback storage are allocated only when actually registered
during setup, before sealing. Registration identities/control blocks are
never recycled into a different subscription.

After setup, library-owned task queue operations and ordinary dispatch of
pre-registered callbacks do not need to allocate. Posting is permitted
from the owner and other threads, including move of a preconstructed
`task`. Constructing a `std::move_only_function` from a large or unsuitable
callable can allocate **before the API is entered**; there is no portable
query for its storage policy. Callers that need allocation-free submission
must construct allocating task objects before entering their measured path,
or verify their callable construction separately. Moving/destroying a
user-defined target, user callback logic, exception construction, and
external dependencies are outside the library-owned guarantee. Retirement
and terminal shutdown can deallocate storage (including arbitrary captured
user resources); this is a zero-new-allocation profile, not a no-heap-access
or constant-time profile. System calls can allocate kernel memory; the
mutex may contend, the OS may preempt the owner, and callback duration,
scheduler latency and page faults have no maximum guaranteed here.

The test executable `tinyevent_bounded_profile_test` checks allocation
requests using executable-local replacements for ordinary, array, aligned
and nothrow C++ new/delete in unsanitized Debug and Release builds. The
functional tests also run under sanitizers without overriding their
allocation interceptors. Measurements include the first dispatch (no
warm-up), partial ready batches and duplicate fd watches, periodic
rescheduling, cancellation and retirement, signal delivery, queue
backpressure/reuse, cross-thread wake and cooperative shutdown. This counts
C++ new requests, **not** direct C malloc or kernel allocation. See
[performance measurements](performance.md) for the reproducible benchmark
and observed results. No latency threshold or hard real-time claim is made.
