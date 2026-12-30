#pragma once

#include <tinyevent/detail/wait_backend.hpp>

#include <sys/epoll.h>

namespace tinyevent::detail {

using epoll_wait_function = int (*)(int, epoll_event*, int, int);
[[nodiscard]] auto make_epoll_backend(
    epoll_wait_function wait_call = ::epoll_wait) -> result<std::unique_ptr<wait_backend>>;

} // namespace tinyevent::detail
