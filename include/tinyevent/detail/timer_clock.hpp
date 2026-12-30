#pragma once

#include <tinyevent/result.hpp>

#include <chrono>
#include <cmath>
#include <functional>
#include <limits>
#include <numeric>
#include <type_traits>

namespace tinyevent::detail {

using timer_clock = std::chrono::steady_clock;
using clock_source = std::move_only_function<timer_clock::time_point() const noexcept>;

// Native durations remain exact. Other chrono units are converted through a
// wide floating representation and rounded up to the next native tick.
// Range checks precede the narrowing integer conversion, avoiding overflow
// even for large or non-finite user-supplied duration representations.
template<typename Rep, typename Period>
    requires std::is_arithmetic_v<Rep>
[[nodiscard]] auto checked_timer_duration(
    std::chrono::duration<Rep, Period> input) noexcept -> result<timer_clock::duration> {
    using duration = timer_clock::duration;
    using native_rep = duration::rep;
    static_assert(std::is_integral_v<native_rep> && std::is_signed_v<native_rep>);
    if constexpr (std::is_same_v<decltype(input), duration>) {
        return input;
    } else {
        // Cross-reduce the unit factors first. Computing the scale in the
        // wide representation also avoids compile-time ratio_divide overflow
        // for unusually large but valid chrono periods.
        constexpr auto num_gcd = std::gcd(Period::num, duration::period::num);
        constexpr auto den_gcd = std::gcd(Period::den, duration::period::den);
        const auto numerator = static_cast<long double>(Period::num / num_gcd) *
                               static_cast<long double>(duration::period::den / den_gcd);
        const auto denominator = static_cast<long double>(Period::den / den_gcd) *
                                 static_cast<long double>(duration::period::num / num_gcd);
        const auto count = static_cast<long double>(input.count());
        const auto ticks = count * numerator / denominator;
        if (std::isnan(ticks)) {
            return std::unexpected(make_error_code(runtime_errc::invalid_argument));
        }
        const auto rounded = (count > 0 && ticks == 0) ? 1.0L : std::ceil(ticks);
        // The positive exclusive bound is exactly representable as a power of
        // two, unlike INT64_MAX on implementations with narrower long double.
        const auto exclusive = std::ldexp(1.0L, std::numeric_limits<native_rep>::digits);
        if (!std::isfinite(rounded) || rounded < -exclusive || rounded >= exclusive) {
            return std::unexpected(make_error_code(runtime_errc::deadline_overflow));
        }
        return duration{static_cast<native_rep>(rounded)};
    }
}

[[nodiscard]] inline auto add_positive_duration(
    timer_clock::time_point base, timer_clock::duration delay) noexcept
    -> result<timer_clock::time_point> {
    if (delay <= timer_clock::duration::zero()) {
        return base;
    }
    if (base > timer_clock::time_point::max() - delay) {
        return std::unexpected(make_error_code(runtime_errc::deadline_overflow));
    }
    return base + delay;
}

[[nodiscard]] inline auto next_periodic_deadline(
    timer_clock::time_point previous, timer_clock::time_point now,
    timer_clock::duration period) noexcept -> result<timer_clock::time_point> {
    using rep = timer_clock::duration::rep;
    using unsigned_rep = std::make_unsigned_t<rep>;
    if (period <= timer_clock::duration::zero() || now < previous) {
        return std::unexpected(make_error_code(runtime_errc::invalid_argument));
    }
    // Difference can span the complete signed clock range. Unsigned
    // subtraction gives the exact nonnegative elapsed tick count without
    // overflowing a signed duration or multiplying missed periods.
    const auto elapsed = static_cast<unsigned_rep>(now.time_since_epoch().count()) -
                         static_cast<unsigned_rep>(previous.time_since_epoch().count());
    const auto period_ticks = static_cast<unsigned_rep>(period.count());
    const auto remaining = period_ticks - elapsed % period_ticks;
    return add_positive_duration(now, timer_clock::duration{static_cast<rep>(remaining)});
}

} // namespace tinyevent::detail
