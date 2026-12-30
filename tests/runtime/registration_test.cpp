#include <tinyevent/detail/callback.hpp>
#include <tinyevent/detail/registration_registry.hpp>
#include <tinyevent/registration.hpp>
#include <tinyevent/task.hpp>

#include <cstdlib>
#include <iostream>
#include <memory>
#include <thread>
#include <type_traits>
#include <utility>

namespace {

auto check(bool condition, const char* message) -> void {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

using registry = tinyevent::detail::registration_registry<tinyevent::task>;
using tinyevent::registration;
using tinyevent::registration_id;
using tinyevent::runtime_errc;

auto invoke = [](tinyevent::task& task) {
    return tinyevent::detail::invoke_callback(task);
};

struct destruction_probe {
    bool& destroyed;
    explicit destruction_probe(bool& flag) : destroyed(flag) {}
    ~destruction_probe() { destroyed = true; }
};

} // namespace

auto main() -> int {
    static_assert(!std::is_copy_constructible_v<registration>);
    static_assert(std::is_nothrow_move_constructible_v<registration>);
    static_assert(std::is_nothrow_move_assignable_v<registration>);

    registry entries;
    registration first;
    registration second;
    registration added;
    int calls = 0;
    bool destroyed = false;

    auto one = entries.add(tinyevent::task{
        [&, lifetime = std::make_unique<destruction_probe>(destroyed)] {
            (void)lifetime;
            ++calls;
            check(first.cancel().has_value(), "self cancellation");
            check(second.cancel().has_value(), "cancel another");
            check(!destroyed, "active payload must remain alive");

            auto nested = entries.dispatch(second.id(), invoke);
            check(!nested && nested.error() == runtime_errc::reentrant_dispatch,
                  "nested dispatch rejected");
            auto collect = entries.collect_retired();
            check(!collect && collect.error() == runtime_errc::reentrant_dispatch,
                  "collection while active rejected");

            auto new_entry = entries.add(tinyevent::task{[&] { calls += 10; }});
            check(new_entry.has_value(), "register during dispatch");
            added = std::move(*new_entry);
        }});
    check(one.has_value(), "first registration");
    first = std::move(*one);
    const registration_id original = first.id();

    auto two = entries.add(tinyevent::task{[&] { calls += 100; }});
    check(two.has_value(), "second registration");
    second = std::move(*two);

    const auto dispatched = entries.dispatch(first.id(), invoke);
    check(dispatched && *dispatched && calls == 1, "first dispatch");
    check(!first.active() && !second.active() && !destroyed,
          "cancellations visible, payload not yet destroyed");
    auto skipped = entries.dispatch(second.id(), invoke);
    check(skipped && !*skipped && calls == 1, "cancelled callback skipped");

    const auto retired = entries.collect_retired();
    check(retired && *retired == 2 && destroyed, "safe retirement");
    check(first.cancel().has_value(), "idempotent expired cancellation");
    check(added.id().value > second.id().value, "monotonic identity");
    auto stale = entries.dispatch(original, invoke);
    check(stale && !*stale, "old identity never revived");
    const auto next = entries.dispatch(added.id(), invoke);
    check(next && *next && calls == 11, "new registration runs later");

    auto wrong_thread = entries.add(tinyevent::task{[] {}});
    check(wrong_thread.has_value(), "cross-thread case registration");
    registration foreign = std::move(*wrong_thread);
    const auto foreign_id = foreign.id();
    bool rejected = false;
    {
        std::jthread worker([&] {
            auto result = foreign.cancel();
            rejected = !result && result.error() == runtime_errc::wrong_thread;
        });
    }
    check(rejected && foreign.active(), "explicit wrong-thread cancellation");
    {
        std::jthread worker([owned = std::move(foreign)] {
            // Destruction logically abandons without mutating the registry.
            check(owned.active(), "move transfers registration");
        });
    }
    auto abandoned = entries.dispatch(foreign_id, invoke);
    check(abandoned && !*abandoned, "abandoned registration skipped");
    check(entries.collect_retired().has_value(), "retire abandoned");

    registration_id dropped_id;
    {
        auto dropped = entries.add(tinyevent::task{[] {}});
        check(dropped.has_value(), "discardable registration");
        dropped_id = dropped->id();
    }
    auto dropped_dispatch = entries.dispatch(dropped_id, invoke);
    check(dropped_dispatch && !*dropped_dispatch, "discard cancels");
    check(entries.collect_retired().has_value(), "retire discard");

    auto replacing_first = entries.add(tinyevent::task{[] {}});
    auto replacing_second = entries.add(tinyevent::task{[] {}});
    check(replacing_first && replacing_second, "replacement registrations");
    const auto replaced_id = replacing_first->id();
    const auto replacement_id = replacing_second->id();
    *replacing_first = std::move(*replacing_second);
    check(!replacing_second->active() && replacing_first->id() == replacement_id,
          "move assignment transfers handle");
    auto replaced_dispatch = entries.dispatch(replaced_id, invoke);
    check(replaced_dispatch && !*replaced_dispatch, "old handle cancelled on replacement");

    registry bounded{1};
    auto initial = bounded.add(tinyevent::task{[] {}});
    check(initial.has_value(), "bounded registration");
    auto overflow = bounded.add(tinyevent::task{[] {}});
    check(!overflow && overflow.error() == runtime_errc::capacity_exhausted,
          "capacity failure");
    check(initial->cancel().has_value(), "bounded cancellation");
    auto reclaimed = bounded.collect_retired();
    check(reclaimed && *reclaimed == 1, "reclaimed capacity");
    auto replacement = bounded.add(tinyevent::task{[] {}});
    check(replacement && replacement->id() != initial->id(), "identity not reused");

    registration survivor;
    {
        registry scoped;
        auto handle = scoped.add(tinyevent::task{[] {}});
        check(handle.has_value(), "scoped registration");
        survivor = std::move(*handle);
        check(survivor.active(), "live handle");
    }
    check(!survivor.active() && survivor.cancel().has_value(), "outlives registry");

    registry stopping;
    registration stop_handle;
    bool stopped_payload_destroyed = false;
    auto stop_result = stopping.add(tinyevent::task{
        [&, lifetime = std::make_unique<destruction_probe>(stopped_payload_destroyed)] {
            (void)lifetime;
            check(stopping.shutdown().has_value(), "shutdown from dispatch");
            check(!stop_handle.active(), "shutdown cancels");
            check(!stopped_payload_destroyed, "shutdown retains active payload");
        }});
    check(stop_result.has_value(), "stop registration");
    stop_handle = std::move(*stop_result);
    auto stop_dispatch = stopping.dispatch(stop_handle.id(), invoke);
    check(stop_dispatch && *stop_dispatch, "shutdown callback dispatch");
    auto stop_retired = stopping.collect_retired();
    check(stop_retired && *stop_retired == 1 && stopped_payload_destroyed,
          "shutdown storage retirement");
    auto after_stop = stopping.add(tinyevent::task{[] {}});
    check(!after_stop && after_stop.error() == runtime_errc::stopped,
          "closed registry cannot accept work");

    check(entries.shutdown().has_value(), "shutdown remaining entries");
    check(!added.active(), "shutdown invalidates live handle");
    return EXIT_SUCCESS;
}
