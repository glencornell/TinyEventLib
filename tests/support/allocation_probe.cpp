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

void count_and_inject() {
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

void* allocate(std::size_t size) {
    count_and_inject();
    if (void* ptr = std::malloc(size == 0 ? 1 : size)) {
        return ptr;
    }
    throw std::bad_alloc{};
}

void* allocate_aligned(std::size_t size, std::align_val_t alignment) {
    count_and_inject();
    void* ptr = nullptr;
    if (::posix_memalign(&ptr, static_cast<std::size_t>(alignment), size == 0 ? 1 : size) == 0) {
        return ptr;
    }
    throw std::bad_alloc{};
}
} // namespace

std::size_t tinyevent::test::allocation_count() noexcept {
    return calls.load(std::memory_order_relaxed);
}

void tinyevent::test::fail_allocation_after(std::size_t successes) noexcept {
    remaining = successes;
    failed = false;
}
void tinyevent::test::clear_allocation_failure() noexcept { remaining.reset(); }
bool tinyevent::test::allocation_failure_fired() noexcept { return failed; }

void* operator new(std::size_t size) { return allocate(size); }
void* operator new[](std::size_t size) { return allocate(size); }
void* operator new(std::size_t size, std::align_val_t align) { return allocate_aligned(size, align); }
void* operator new[](std::size_t size, std::align_val_t align) { return allocate_aligned(size, align); }
void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    try { return allocate(size); } catch (...) { return nullptr; }
}
void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
    try { return allocate(size); } catch (...) { return nullptr; }
}
void* operator new(std::size_t size, std::align_val_t align, const std::nothrow_t&) noexcept {
    try { return allocate_aligned(size, align); } catch (...) { return nullptr; }
}
void* operator new[](std::size_t size, std::align_val_t align, const std::nothrow_t&) noexcept {
    try { return allocate_aligned(size, align); } catch (...) { return nullptr; }
}

void operator delete(void* ptr) noexcept { std::free(ptr); }
void operator delete[](void* ptr) noexcept { std::free(ptr); }
void operator delete(void* ptr, std::size_t) noexcept { std::free(ptr); }
void operator delete[](void* ptr, std::size_t) noexcept { std::free(ptr); }
void operator delete(void* ptr, std::align_val_t) noexcept { std::free(ptr); }
void operator delete[](void* ptr, std::align_val_t) noexcept { std::free(ptr); }
void operator delete(void* ptr, std::size_t, std::align_val_t) noexcept { std::free(ptr); }
void operator delete[](void* ptr, std::size_t, std::align_val_t) noexcept { std::free(ptr); }
void operator delete(void* ptr, const std::nothrow_t&) noexcept { std::free(ptr); }
void operator delete[](void* ptr, const std::nothrow_t&) noexcept { std::free(ptr); }
void operator delete(void* ptr, std::align_val_t, const std::nothrow_t&) noexcept { std::free(ptr); }
void operator delete[](void* ptr, std::align_val_t, const std::nothrow_t&) noexcept { std::free(ptr); }
