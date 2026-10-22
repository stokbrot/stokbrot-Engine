#include "stok/core/memory.hpp"

// Allocation counting inside the engine DLL (Task 8.1, decision 060). A program that replaces the global operator new (the test executable,
// tests/support/alloc_counter.cpp) only changes ITS OWN calls: allocations made inside a shared engine library bind to the library's operator
// new, so a "no allocations in this loop" test of engine code would pass without measuring anything. With STOK_COUNT_ALLOCATIONS (CMake
// option, ON by default) the engine replaces operator new/delete for itself too and counts per thread; tests add that to their own count.

#include <cstdlib>
#include <new>

#if defined(_WIN32)
#include <malloc.h>
#endif

#if defined(STOK_COUNT_ALLOCATIONS_IN_ENGINE)

namespace {

thread_local int64_t t_allocations = 0;

void *allocate(std::size_t size) {
    ++t_allocations;
    if (void *memory = std::malloc(size ? size : 1)) {
        return memory;
    }
    throw std::bad_alloc();
}

void *allocateAligned(std::size_t size, std::size_t alignment) {
    ++t_allocations;
#if defined(_WIN32)
    if (void *memory = _aligned_malloc(size ? size : 1, alignment)) {
        return memory;
    }
#else
    if (void *memory = std::aligned_alloc(alignment, ((size ? size : 1) + alignment - 1) / alignment * alignment)) {
        return memory;
    }
#endif
    throw std::bad_alloc();
}

void freeAligned(void *memory) {
#if defined(_WIN32)
    _aligned_free(memory);
#else
    std::free(memory);
#endif
}

} // namespace

namespace stok {
int64_t engineThreadAllocationCount() { return t_allocations; }
bool engineCountsAllocations() { return true; }
} // namespace stok

void *operator new(std::size_t size) { return allocate(size); }
void *operator new[](std::size_t size) { return allocate(size); }
void *operator new(std::size_t size, const std::nothrow_t &) noexcept {
    try {
        return allocate(size);
    } catch (...) {
        return nullptr;
    }
}
void *operator new[](std::size_t size, const std::nothrow_t &) noexcept {
    try {
        return allocate(size);
    } catch (...) {
        return nullptr;
    }
}
void *operator new(std::size_t size, std::align_val_t alignment) { return allocateAligned(size, static_cast<std::size_t>(alignment)); }
void *operator new[](std::size_t size, std::align_val_t alignment) { return allocateAligned(size, static_cast<std::size_t>(alignment)); }

void operator delete(void *memory) noexcept { std::free(memory); }
void operator delete[](void *memory) noexcept { std::free(memory); }
void operator delete(void *memory, std::size_t) noexcept { std::free(memory); }
void operator delete[](void *memory, std::size_t) noexcept { std::free(memory); }
void operator delete(void *memory, const std::nothrow_t &) noexcept { std::free(memory); }
void operator delete[](void *memory, const std::nothrow_t &) noexcept { std::free(memory); }
void operator delete(void *memory, std::align_val_t) noexcept { freeAligned(memory); }
void operator delete[](void *memory, std::align_val_t) noexcept { freeAligned(memory); }
void operator delete(void *memory, std::size_t, std::align_val_t) noexcept { freeAligned(memory); }
void operator delete[](void *memory, std::size_t, std::align_val_t) noexcept { freeAligned(memory); }

#else

namespace stok {
int64_t engineThreadAllocationCount() { return 0; }
bool engineCountsAllocations() { return false; }
} // namespace stok

#endif
