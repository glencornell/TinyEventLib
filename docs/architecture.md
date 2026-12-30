# Architecture

TinyEventLib is an embeddable Linux C++23 event runtime, not an application
framework. The public interface consists of explicit loop ownership,
scoped registrations, typed readiness, monotonic timers, task submission
and optional signals and structured threads. This document describes the
implementation; [API contracts](contracts.md) define observable behavior.

## Components and dependencies

```mermaid
flowchart TD
    App[Application / controller] --> Loop[event_loop · single owner]
    App --> Worker[event_loop_thread · optional]
    Worker --> Loop
    Producers[Producer threads] --> Sender[submission_handle · weak capability]
    Sender --> Queue[submission_state · bounded FIFO]
    Loop --> Queue
    Queue --> Wake[eventfd · owned by submission state]
    Loop --> Registry[Readiness and timer registries]
    Loop --> Timers[Ordered monotonic deadline map]
    Loop --> Wait[wait_backend · private]
    Wait --> Poll[poll backend]
    Wait --> Epoll[epoll backend]
    Wait -. borrows wake descriptor .-> Wake
    App --> Signals[signal_service · owner]
    Signals --> SFD[signalfd · owned by service]
    Signals -->|private watch| Loop
    Registry --> Callbacks[Owned callbacks / safe retirement]
```

| Component | Responsibility and source |
| --- | --- |
| `event_loop` | Owns dispatch, state transitions, timer deadlines, readiness batch and registry retirement. Its private implementation is in `src/event_loop.cpp`. |
| `registration`, registry/state | Move-only public handle weakly observes an immutable-identity control block; registry owns callback storage and controls claim/cancel/retirement. See `include/tinyevent/detail/registration_registry.hpp`. |
| `submission_handle`, submission state | Weak producer capability; synchronized FIFO, preallocated task nodes, stop flag and private eventfd. See `include/tinyevent/detail/submission_state.hpp`. |
| `wait_backend` | Internal readiness/deadline interface; translates OS results to registration tokens, never invokes user code. Linux implementations are in `src/linux/`. Poll rebuilds native interest snapshots; epoll persists descriptor groups. |
| `unique_fd`, `borrowed_fd` | Separate exclusive ownership from a descriptor number. A watch borrows an fd and never changes its flags. |
| `signal_service` | Optional process-wide managed signal coordinator; owns signalfd and one private loop watch, plus its own subscription registry. |
| `event_loop_thread` | Optional controller-owned jthread; creates, initializes, dispatches and destroys one loop on its worker and returns its terminal result through join. |

## Dispatch and lifecycle

One owner calls `run()` (wait until work/deadline/stop) or `run_once()`
(nonblocking turn). The loop starts **ready**, executes **running**, enters
**stopping** on a stop request, then becomes **stopped** permanently.
A successful nonterminal single turn returns to ready. Errors in the
backend or a callback fail-stop and return a typed result.

A turn:

1. Observe stop and retire cancelled records. If no retained readiness
   batch remains, choose an absolute monotonic deadline (or idle wait);
   never block while runnable work is pending.
2. Obtain native readiness and drain the coalesced eventfd notification.
3. Claim a bounded FIFO task snapshot; tasks posted during this phase
   wait for a subsequent turn.
4. Dispatch a bounded readiness batch using live registration identities.
   Retain unconsumed notifications; skip cancelled/stale tokens.
5. Dispatch due timers in deadline order. Periodic deadlines preserve phase
   and coalesce missed periods; no burst catch-up.
6. Retire callbacks and kernel interests safely, observing stop between
   claims. On terminal stop, close admission, shut down the backend before
   closing its borrowed wake fd, discard unclaimed tasks and invalidate
   registrations.

The three per-turn budgets limit callback counts, not callback duration.
User code is never invoked by the wait backend or under the submission
mutex. Exceptions crossing the dispatch boundary become
`callback_failed` or `allocation_failed` rather than escaping the loop.

## Ownership and concurrency decisions

- A factory returns a uniquely owned nonmovable loop; its live operations
  and dispatch are owner-affine. Handles use weak lifetime control, never
  prolong the loop or descriptor lifetime.
- Scoped cancellation prevents future claims. It cannot interrupt a
  callback already executing or replace synchronous fd unwatch. Monotonic
  logical identities, independent of fd numbers, prevent stale readiness
  from reaching a new registration after descriptor reuse.
- Producers post via copies of a sender, not the owner's loop pointer.
  The bounded queue leases and publishes nodes under synchronization;
  callable moves/destruction occur outside the mutex. An eventfd wake
  closes the race between queue admission and a blocking kernel wait.
- Signals are consumed as fd readiness, not conventional async-handler
  callbacks. Establish managed masks before worker creation, quiesce
  producers, stop/join workers, and close the service outside dispatch
  before restoring the prior mask and destroying the loop.
- General mode permits dynamic registrations; bounded mode seals the
  registration topology at the first dispatch. It reuses reserved
  library-owned buffers and task nodes; setup, user callables, retirement,
  mutex contention and kernel scheduling remain outside a hard
  real-time guarantee. See the [performance evidence](performance.md).

## Platform and scope

The task/result, callback, registry and timer vocabulary uses standard
C++23 types. Linux descriptor capabilities are explicit, and wait
implementation details, signal and fd operations live in Linux-specific
headers/sources. The public loop currently exposes borrowed Linux fds and
its implementation uses eventfd; the core is not yet an OS-independent
executor. Keep these boundaries clear rather than emulating POSIX
capabilities for other systems. A future FreeRTOS feasibility study may
evaluate which contracts can be separated from Linux; no port, dependency
or compatibility claim exists. io_uring is out of scope.

Avoid global dispatchers, hidden ownership, speculative allocators or
general-purpose executors. Any expansion of the supported API or platform
scope requires a demonstrated consumer need, design review and conformance
evidence. See the [coding standard](coding-standard.md) and
[reliability evidence](reliability.md).
