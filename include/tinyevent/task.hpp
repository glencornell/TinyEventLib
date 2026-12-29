#pragma once

#include <functional>

namespace tinyevent {

// Owns the callable. An empty task is not a valid submission.
// Construction may allocate; see the runtime allocation policy.
using task = std::move_only_function<void()>;

} // namespace tinyevent
