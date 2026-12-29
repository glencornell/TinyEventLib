#pragma once

#include <tinyevent/detail/wait_backend.hpp>

#include <poll.h>

namespace tinyevent::detail {

// Internal fault injection point for deterministic syscall/error tests.
using poll_function = int (*)(pollfd*, nfds_t, int);

[[nodiscard]] result<std::unique_ptr<wait_backend>> make_poll_backend(
    poll_function poll_call = ::poll);

} // namespace tinyevent::detail
