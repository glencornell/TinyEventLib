# Architecture

The [contracts](contracts.md) specify public behavior; this page explains
the implementation.

```mermaid
flowchart TD
    Producer[Producer threads] --> Sender[submission_handle]
    Sender --> Queue[Bounded FIFO + eventfd]
    Worker[event_loop_thread · optional] --> Loop[event_loop · owner]
    Queue --> Loop
    Loop --> Registry[Registration registries]
    Loop --> Deadlines[Monotonic timer map]
    Loop --> Wait[wait_backend]
    Wait --> Poll[poll]
    Wait --> Epoll[epoll]
    Signals[signal_service / signalfd] -->|private watch| Loop
    Registry --> Callbacks[Owned callbacks]
```

| Component | Implementation |
| --- | --- |
| Event loop | `src/event_loop.cpp`: state, turn budgets, ready batch, deadlines and retirement. |
| Registry | `detail/registration_registry.hpp`: callback payloads, monotonic tokens and safe retirement. Handles weakly reference control blocks. |
| Submission | `detail/submission_state.hpp`: leased preallocated task nodes, synchronized publication and wake fd. |
| Wait backend | `detail/wait_backend.hpp`, `src/linux/`: translate readiness into tokens; no callbacks. Poll rebuilds a native snapshot; epoll persists descriptor groups. |
| Signal service | `src/linux/signal_service.cpp`: signal mask and signalfd, private readiness watch and subscription registry. |
| Worker | `src/event_loop_thread.cpp`: one jthread owns loop; controller observes startup and join results. |

## Dispatch turn

Retire cancelled records → wait to next deadline or wake → drain eventfd →
claim FIFO tasks → dispatch ready tokens → run due timers → retire again.
Preserve partial readiness batches. Registry identities avoid stale delivery
on fd reuse; epoll group tokens preserve identity through updates.

## Design constraints

- No application callback or callable move/destruction under the queue mutex.
  Close admission, shut down backend, then close its borrowed wake fd under
  the producer mutex. Preserve this order on partial initialization too.
- Keep callback payloads until invocation returns; release kernel interests
  before borrowed descriptors can close. Timer rescheduling reuses map nodes.
- C++ task, timer and registration vocabulary is independent of kernel APIs;
  Linux-specific descriptor, wait, wake and signal capabilities remain
  explicit. Future FreeRTOS feasibility can assess this boundary without
  making portability claims about the current loop.
