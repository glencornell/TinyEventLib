// Linked only into measurement executables, never into the library.
#include "allocation_probe.hpp"

#include <atomic>
#include <cstdlib>
#include <new>
#include <optional>

namespace {
std::atomic<std::size_t> calls{0};
thread_local std::optional<std::size_t> remaining;
thread_local bool failed{false};

auto count_and_inject() -> void {
    calls.fetch_add(1, std::memory_order_relaxed);
    if (remaining) {
        if (*remaining == 0) {
            remaining.reset();
            failed = true;
            throw std::bad_alloc{};
        }
        --*remaining;
    }
}

auto allocate(std::size_t size) -> void* {
    count_and_inject();
    if (void* ptr = std::malloc(size == 0 ? 1 : size)) {
        return ptr;
    }
    throw std::bad_alloc{};
}

auto allocate_aligned(std::size_t size, std::align_val_t alignment) -> void* {
    count_and_inject();
    void* ptr = nullptr;
    if (::posix_memalign(&ptr, static_cast<std::size_t>(alignment), size == 0 ? 1 : size) == 0) {
        return ptr;
    }
    throw std::bad_alloc{};
}
} // namespace

auto tinyevent::test::allocation_count() noexcept -> std::size_t {
    return calls.load(std::memory_order_relaxed);
}

auto tinyevent::test::fail_allocation_after(std::size_t successes) noexcept -> void {
    remaining = successes;
    failed = false;
}
auto tinyevent::test::clear_allocation_failure() noexcept -> void { remaining.reset(); }
auto tinyevent::test::allocation_failure_fired() noexcept -> bool { return failed; }

auto operator new(std::size_t size) -> void* { return allocate(size); }
auto operator new[](std::size_t size) -> void* { return allocate(size); }
auto operator new(std::size_t size, std::align_val_t align)
    -> void* {
    return allocate_aligned(size, align);
}
auto operator new[](std::size_t size, std::align_val_t align) -> void* { return allocate_aligned(size, align); }
auto operator new(std::size_t size, const std::nothrow_t&) noexcept -> void* {
    try { return allocate(size); } catch (...) { return nullptr; }
}
auto operator new[](std::size_t size, const std::nothrow_t&) noexcept -> void* {
    try { return allocate(size); } catch (...) { return nullptr; }
}
auto operator new(std::size_t size, std::align_val_t align, const std::nothrow_t&) noexcept
    -> void* {
    try { return allocate_aligned(size, align); } catch (...) { return nullptr; }
}
auto operator new[](std::size_t size, std::align_val_t align, const std::nothrow_t&) noexcept -> void* {
    try { return allocate_aligned(size, align); } catch (...) { return nullptr; }
}

auto operator delete(void* ptr) noexcept -> void { std::free(ptr); }
auto operator delete[](void* ptr) noexcept -> void { std::free(ptr); }
auto operator delete(void* ptr, std::size_t) noexcept -> void { std::free(ptr); }
auto operator delete[](void* ptr, std::size_t) noexcept -> void { std::free(ptr); }
auto operator delete(void* ptr, std::align_val_t) noexcept -> void { std::free(ptr); }
auto operator delete[](void* ptr, std::align_val_t) noexcept -> void { std::free(ptr); }
auto operator delete(void* ptr, std::size_t, std::align_val_t) noexcept -> void { std::free(ptr); }
auto operator delete[](void* ptr, std::size_t, std::align_val_t) noexcept -> void { std::free(ptr); }
auto operator delete(void* ptr, const std::nothrow_t&) noexcept -> void { std::free(ptr); }
auto operator delete[](void* ptr, const std::nothrow_t&) noexcept -> void { std::free(ptr); }
auto operator delete(void* ptr, std::align_val_t, const std::nothrow_t&) noexcept
    -> void {
    std::free(ptr);
}
auto operator delete[](void* ptr, std::align_val_t, const std::nothrow_t&) noexcept -> void { std::free(ptr); }
