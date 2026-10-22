#include "support/alloc_counter.hpp"

#include "stok/core/memory.hpp"

#include <cstdlib>
#include <new>

#if defined(_WIN32)
#include <malloc.h>
#endif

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

namespace stok::test {
int64_t threadAllocationCount() { return t_allocations + stok::engineThreadAllocationCount(); }
} // namespace stok::test

// Every form of global operator new/delete, so no allocation can bypass the counter.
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
