# TV-14: Representative audio and I/O integration

## Decision and scope

The Linux C++23 runtime has a usable **synthetic** audio/control-plane pilot
without any new production API. This verifies the runtime composition and
ownership model, not ALSA hardware behavior or end-to-end RTP audio quality.
There is no ALSA, codec, RTP, Qt, io_uring or FreeRTOS dependency in the
library or example. The actual `trx3` adoption is separate.

The executable [audio_io_pilot.cpp](../examples/audio_io_pilot.cpp) is an
application, not a proposed audio framework. It uses `tinyevent`'s opt-in
`tv` alias, typed expected results, move-only registrations, exclusive fd
owners and the bounded runtime profile. It transfers deterministic
synthetic 240-frame stereo S16 blocks at 48 kHz (5 ms nominal period)
over nonblocking Linux UNIX sequenced-packet socket pairs. This is not
an audio recording or a hardware device simulator with realistic DMA,
clock drift, underruns or partial frame transfers. Packet boundaries
simplify correctness verification; real PCM and network backends can have
different transfer semantics.

## Run it

```sh
cmake -S . -B build -DCMAKE_CXX_COMPILER=g++-14 \
    -DCMAKE_BUILD_TYPE=Release -DTINYEVENT_BUILD_EXAMPLES=ON \
    -DTINYEVENT_WARNINGS_AS_ERRORS=ON
cmake --build build --target tinyevent_audio_io_pilot --parallel
./build/tinyevent_audio_io_pilot poll 400
./build/tinyevent_audio_io_pilot epoll 400 worker
ctest --test-dir build -R tinyevent_audio_io --output-on-failure
```

The optional arguments are backend (`poll` by default), block count
(1–10000, default 200), and literal `worker` to enable a second, structured
event-loop thread. Examples can be built with tests disabled. When tests
are enabled, CI runs 12-block owner-only and worker configurations on both
backends, under all existing compiler and sanitizer profiles. Those are
functional tests, not performance gates.

## Architecture and bounded work

1. Create RAII descriptor owners and preallocate application buffers,
   measurement storage and (optional) control-plane round-trip tasks.
   Create the owner loop and a signal service for SIGINT and SIGTERM
   before starting any worker.
2. Register capture, playback and sink descriptor watches, a periodic
   5 ms timer, a liveness watchdog and scoped signal subscriptions
   before sealing the owner loop. Register nothing after dispatch starts.
   Both loops use four preallocated task nodes; task, readiness and timer
   callback budgets are each one per turn.
3. The periodic callback attempts to inject exactly one synthetic block.
   The capture callback gains the input by one half and enables writable
   interest only while an output block is pending. A write callback
   transfers the block, disables write interest and re-enables capture.
   A sink callback verifies every sample and its position in the sequence.
   Each device callback performs at most one fresh nonblocking native poll,
   one receive and one send attempt; no unbounded drain loop. When a prior
   block or worker acknowledgment is still in flight, the next timer
   callback records backpressure instead of queuing a catch-up burst.
   A full/temporarily interrupted syscall is retried only on a later wake.
4. The optional worker is an `event_loop_thread`, initialized after
   signal-mask setup (the initializer checks inherited masks). Each admitted
   block sends one preconstructed task to the worker, which posts a
   preconstructed acknowledgment to the owner. Only the owner touches PCM
   and statistics; no shared mutable audio buffers or loop references cross
   threads. The worker is a control-plane exercise, not a DSP offload claim.
5. After all requested blocks and acknowledgments, raise one blocked
   SIGTERM on the owner. The signalfd callback calls `stop()`; there is
   no async signal handler. Cooperatively stop and join the worker, close
   the signal service and check the exact previous signal mask, verify
   registrations expired and borrowed fd flags were preserved, then close
   owned descriptors. An early external SIGINT/SIGTERM stops and cleans up
   the pilot; it intentionally fails the full-workload acceptance check if
   not all blocks completed. The watchdog also fails the run, rather than
   treating a hang as a timing sample. The application must quiesce other
   signal producers before restoring masks, as in the library contract.

Every successful run also exercises two setup-time checks:

- **Complete native descriptor set:** duplicate read/write entries for a
  socket, a pipe with HUP and a pipe with ERR are all simultaneously ready.
  The runtime callback budget is one. The first callback refreshes the
  entire ordered native `pollfd` array via `poll(..., 0)` and verifies all
  four `revents`, then drains input and refreshes again to verify stale
  readiness is not retained.
- **Real backpressure:** a bounded setup loop fills a small nonblocking
  socket send buffer. A writable watch does not dispatch while it is full.
  Draining the peer restores writability; exactly one callback sends a
  packet and disables interest. A subsequent turn does not spin on
  writable readiness, and explicit `unwatch()` precedes closing that fd.

These checks assert behavior, data integrity, ownership and progress; they
do not require a particular sleep duration or a wall-clock jitter threshold.

### Aggregate readiness: an important consumer distinction

The runtime deliberately delivers typed readiness **per logical
registration**. A `readiness_per_turn` budget can split a kernel batch over
multiple turns; interests may change before buffered notifications are
delivered. Therefore accumulating callbacks until a guessed "end of batch"
and feeding them to a multi-descriptor API is incorrect. A callback is a
wake hint, not a complete device-specific readiness snapshot.

For a consumer requiring a full native array, preserve the original
ordered descriptors and request masks, register supported wake interests,
and on any wake call a **fresh, nonblocking** native `poll(..., 0)` over
the whole array. Clear/repopulate `revents` on every refresh including an
interrupted call. Interpret that complete array through the consumer's
native decoder, including error/hangup/invalid. Do not invent aggregate
`revents` from a partial runtime callback; do not assume that the fresh
poll is the original epoll snapshot or that readiness guarantees the next
I/O succeeds. Retry EAGAIN cooperatively. This extra syscall is an explicit
compatibility cost and is included in pilot dispatch measurements. It may
be optimized in the consumer after measurement, not by exposing a
backend-specific API prematurely.

The pilot maps POLLIN, POLLOUT and POLLPRI to supported wake interests;
terminal reports are not requested interests. Validate other native bits
against the target's actual descriptors; the typed mask is deliberately
not an exhaustive Linux poll bitmask. Preserve duplicate entries and
native order for the decoder. If a descriptor is unsupported by epoll
(e.g. EPERM), choose poll explicitly during setup or a different consumer
path; no silent backend switch occurs. All registrations are synchronously
unwatched before replacing/closing their still-open borrowed descriptors,
or the loop is stopped first. Device topology changes in bounded mode
require a stopped/recreated loop (or choosing general mode).

## Measurements

The sample file [audio-io-samples.txt](audio-io-samples.txt) contains the
raw output from sequential Release trials, including the host and compiler.
There are no timing assertions in CTest. All instrumentation storage is
constructed before the measured dispatch window. The application-local
allocation probe counts process-wide C++ new requests (ordinary/array/
aligned/nothrow) across both loops from before owner dispatch until return;
it does not intercept C malloc, library-external allocators, or kernel
allocations. Sanitized builds do not override allocator interceptors.

- **Timer lateness:** time from an estimated earliest pending periodic
  deadline to callback entry, for periods that inject a block. The initial
  reference is the time immediately before timer registration; the printed
  phase window brackets the actual registration time. Advance the reference
  to the next nominal slot after callback completion, estimating skipped
  slots separately. This is an estimate, not the runtime's internal
  deadline trace, and does not hide a late callback by taking modulo 5 ms.
- **Injection-to-sink:** time from immediately before the capture peer send
  to validation of the corresponding processed output, including native
  aggregate poll, interest updates, the gain calculation, kernel packet
  transfers, bounded turns and host scheduling. It does not include the
  timer's preceding wake delay, real PCM DMA, codecs or network delivery.
- **Injection-to-ack:** optional control-plane round trip from the same
  injection timestamp, including task admission/wake, worker scheduling and
  main loop dispatch. It is not a DSP execution time.
- **Backpressure/coalescing:** the number of timer callbacks unable to
  inject a new block because an earlier block/ack is in flight or the
  synthetic input send would block, and the *estimated* skipped periodic
  slots. The example completes a fixed number of blocks eventually; it
  does not claim to play every physical device period or measure XRUNs.

The test host was Linux 6.18.64 x86-64, AMD EPYC 9V74, GCC 14.2.0,
with 9 CPUs visible to the process; normal shared-host scheduling, no
real-time priority or affinity. Three 400-block trials per configuration
ran sequentially (4,800 blocks, 2,400 cross-thread acknowledgments).
All runs passed the payload/ownership checks and counted zero C++ new
requests during dispatch. The tables show the median of trial medians,
range of trial p99s (not a pooled percentile), and worst observed sample.
Units are microseconds.

| Backend / mode | Metric | Median p50 | Trial p99 range | Worst |
| --- | --- | ---: | ---: | ---: |
| poll / owner only | Timer lateness | 750.4 | 3,540.3–4,477.2 | 26,084.8 |
| poll / owner only | Injection → sink | 26.9 | 436.3–850.0 | 6,180.5 |
| poll / worker | Timer lateness | 689.2 | 2,466.4–2,956.9 | 16,000.5 |
| poll / worker | Injection → sink | 43.3 | 671.1–1,563.1 | 9,478.5 |
| poll / worker | Injection → ack | 112.6 | 1,829.0–2,550.9 | 7,527.5 |
| epoll / owner only | Timer lateness | 693.6 | 2,451.9–3,427.3 | 8,206.3 |
| epoll / owner only | Injection → sink | 33.4 | 285.2–870.0 | 8,246.0 |
| epoll / worker | Timer lateness | 700.3 | 2,126.8–3,375.3 | 20,880.7 |
| epoll / worker | Injection → sink | 58.0 | 734.2–1,120.6 | 6,525.4 |
| epoll / worker | Injection → ack | 146.3 | 1,566.4–2,611.5 | 8,178.7 |

| Backend / mode | Blocks | Backpressure callbacks | Estimated coalesced slots | Elapsed / trial (ms) |
| --- | ---: | ---: | ---: | ---: |
| poll / owner only | 1,200 | 4 | 16 | 2,026.3–2,050.5 |
| poll / worker | 1,200 | 2 | 8 | 2,005.9–2,036.3 |
| epoll / owner only | 1,200 | 1 | 4 | 2,001.4–2,016.3 |
| epoll / worker | 1,200 | 2 | 10 | 2,006.7–2,031.6 |

**Interpretation:** median timer lateness is approximately 0.7 ms,
consistent with millisecond-rounded waits plus host overhead. In these
short trials p99 lateness ranges from about 2.1 to 4.5 ms, and the worst
observed timer lateness is 26.1 ms, over five nominal device periods.
The worst synthetic injection-to-sink observation is 9.5 ms; the worst
control-plane acknowledgment is 8.2 ms. Backpressure and coalescing
occurred; the pilot's bounded policy prevented bursts and eventually
delivered every admitted block, not every elapsed time slot. Neither
backend demonstrated a hard 5 ms deadline. There is no defensible
relative backend winner for this workload from these short, noisy trials.
Real-device validation and an agreed latency budget remain necessary.

## Read-only consumer review: trx3

Reviewed the public consumer source at
[`13393ed`](https://github.com/glencornell/trx3/tree/13393ed93f6ea22d4ff07384922904e3aaacea6a);
no files from that project are imported, modified or compiled here.

| Consumer behavior today | Required migration |
| --- | --- |
| [AppContext.cpp, exec/runAudio](https://github.com/glencornell/trx3/blob/13393ed93f6ea22d4ff07384922904e3aaacea6a/apps/AppContext.cpp#L653-L707) uses a shutdown signal poll loop, audio worker and separate capture thread. Playback polls one fd or sleeps. | Controller owns a signal service before REST/audio/RTP workers exist; stop via submission handles, not periodic shutdown polling. Prove worker stop wakes every blocked wait. Retain explicit dependency ownership. |
| [AudioDevice.hpp](https://github.com/glencornell/trx3/blob/13393ed93f6ea22d4ff07384922904e3aaacea6a/include/rtpAudio/devices/AudioDevice.hpp) exposes a one-`pollfd` readiness interface. [AudioDeviceAlsa.cpp](https://github.com/glencornell/trx3/blob/13393ed93f6ea22d4ff07384922904e3aaacea6a/src/AudioDeviceAlsa.cpp) requests one descriptor, uses `snd_pcm_poll_descriptors_revents` with count one and switches both PCM handles to blocking mode. | Keep PCM ownership outside TinyEventLib; query actual descriptor count and retain the full native set. Use fresh aggregate snapshot for the native decoder. Make capture/playback genuinely nonblocking; handle EAGAIN, short frame transfers, XRUN/recovery and descriptor rebuilds without unbounded blocking or drains inside callbacks. Verify native flags and epoll compatibility per real device/plugin. |
| [PlaybackLoop.hpp](https://github.com/glencornell/trx3/blob/13393ed93f6ea22d4ff07384922904e3aaacea6a/apps/PlaybackLoop.hpp) carries fractional frame periods and resets phase after missed slots. | Prefer hardware readiness for real devices. Nonpollable pacing needs explicit policy: TinyEventLib's periodic timer preserves phase and coalesces missed slots, unlike that reset policy; its interval is rounded to a native tick, not a fractional-period accumulator. Validate long-run drift and decide policy before replacing existing pacing. General-profile rearming can support absolute fractional deadlines, but sealed bounded mode cannot admit new timers after dispatch. |
| [AppContext.cpp, RTP setup](https://github.com/glencornell/trx3/blob/13393ed93f6ea22d4ff07384922904e3aaacea6a/apps/AppContext.cpp#L420-L575) uses uvgRTP session/receive/report hooks. | Do not assume TinyEventLib owns or can borrow the dependency's sockets or callback threads. Quiesce callbacks and define frame ownership and bounded handoff with explicit backpressure; verify library teardown ordering and loss behavior before collapsing threads. |
| [AudioDeviceAsync.cpp](https://github.com/glencornell/trx3/blob/13393ed93f6ea22d4ff07384922904e3aaacea6a/src/AudioDeviceAsync.cpp) owns a recording worker/queue; [RestServer.cpp](https://github.com/glencornell/trx3/blob/13393ed93f6ea22d4ff07384922904e3aaacea6a/src/RestServer.cpp) owns a server thread with a distinct stop contract. | Preserve recording drain/finalization and server cancellation; a runtime terminal stop discards unclaimed tasks and does not automatically drain recording or interrupt blocking HTTP/device code. Keep latency-insensitive work separate initially. |

### Proposed downstream migration sequence

1. Establish baseline hardware and transport metrics for the existing
   application; agree allowed jitter, latency, XRUN, loss, drop and
   shutdown bounds for the actual frame/rate/device configurations.
2. Integrate the installed CMake target on a separate consumer branch.
   Replace only controller signal handling and stop propagation first,
   keeping the other owners and library callbacks intact. Coordinate signal
   masks before workers start; join them before restoring the mask.
3. Generalize device readiness to complete ordered descriptor sets; convert
   ALSA interactions to bounded nonblocking operations. Start with poll
   and a single capture/playback direction. Test null/loopback and real
   capture/playback, including multi-descriptor plugins, EAGAIN/partial
   transfers, XRUN, reopen, hot unplug, and stop during idle/saturated I/O.
   Compare epoll on the same configurations. Do not close borrowed fds
   behind the loop.
4. Migrate nonpollable playback pacing and periodic maintenance after
   accounting for fractional periods and phase policy. Establish a bounded
   PCM buffer ownership/overflow policy. Only seal a stable registration
   topology after setup, including capacity and backpressure tests.
5. Pilot full duplex, recording, REST and third-party RTP callbacks.
   Retain existing worker ownership initially; move only work with
   demonstrated bounded behavior to the owner loop. Stop accepting
   ingress, quiesce dependency callbacks, complete explicitly required
   drain/finalization, stop/join workers, detach watches/close their owners,
   and finally close the signal service on its coordinating owner.
6. Re-run device/codec/transport integration, sustained load, timing
   histograms, sanitizer tests and signal/stop stress. Compare to baseline
   before removing the original paths.

## Release decision and remaining blockers

The standalone pilot can verify that the public runtime composes these
primitives consistently without new library features. It cannot establish
that TinyEventLib meets a particular real-device period budget or that
`trx3` can replace its blocking/threaded architecture safely yet. The
runtime still uses millisecond-rounded Linux wait timeouts; an observed
long tail or stricter target budget may justify investigating a
higher-resolution poll/epoll wait later, not adding io_uring.
No numerical jitter SLO, device hardware, scheduler policy or controlled
network load was supplied for this pilot. No hard-real-time claim is made.

No consumer-specific abstraction belongs in the minimal V2 interface on
this evidence. Actual ALSA/RTP integration and target SLO validation,
including the blocking/dependency issues above, remain gates for adopting
the library in `trx3`, not reasons to claim this synthetic test fails.
They should be tracked in that downstream project and not implemented by
copying application code here. TV-15 (#16) documentation/install/export
verification and maintainer release approval still gate V2 packaging and
release; FreeRTOS feasibility remains deferred.
