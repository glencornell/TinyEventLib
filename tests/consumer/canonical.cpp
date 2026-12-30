// Verify the global alias is not introduced by the canonical headers.
// This TU is compile-only; the consumer executable explicitly opts in.
namespace tv { inline constexpr int independent = 1; }

#include <tinyevent/event_loop.hpp>
#include <tinyevent/event_loop_thread.hpp>
#include <tinyevent/io_events.hpp>
#include <tinyevent/linux/signal_service.hpp>
#include <tinyevent/linux/unique_fd.hpp>
#include <tinyevent/registration.hpp>
#include <tinyevent/result.hpp>
#include <tinyevent/submission_handle.hpp>
#include <tinyevent/task.hpp>

static_assert(tv::independent == 1);
