// Compile only; the same expression is tested with and without discarding
// its [[nodiscard]] result. No public or internal ABI assumptions.
#include <tinyevent/event_loop_thread.hpp>
#include <tinyevent/linux/signal_service.hpp>

#ifndef PROBE
#error PROBE must select a test expression
#endif

#if PROBE == 1
#define EXPRESSION (loop.run_once())
#elif PROBE == 2
#define EXPRESSION (sender.post([] {}))
#elif PROBE == 3
#define EXPRESSION (registration.cancel())
#elif PROBE == 4
#define EXPRESSION (fd.reset())
#elif PROBE == 5
#define EXPRESSION (worker.join())
#elif PROBE == 6
#define EXPRESSION (service.close())
#elif PROBE == 7
#define EXPRESSION (tinyevent::event_loop::create())
#else
#error Unknown test expression
#endif

auto probe(tinyevent::event_loop& loop, tinyevent::submission_handle& sender,
           tinyevent::registration& registration, tinyevent::unique_fd& fd,
           tinyevent::event_loop_thread& worker, tinyevent::signal_service& service) -> void {
    // Suppress parameter warnings independently of the chosen expression.
    (void)loop;
    (void)sender;
    (void)registration;
    (void)fd;
    (void)worker;
    (void)service;
#ifdef DISCARD
    EXPRESSION;
#else
    auto checked = EXPRESSION;
    (void)checked;
#endif
}
