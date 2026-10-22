#pragma once

#include "stok/core/export.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>
#include <vector>

// Memory tools: tags with statistics, a per-frame arena, fixed-size pools.
//
//   FrameArena arena(1 << 20, MemoryTag::Temp);
//   each frame:  arena.reset();  auto *scratch = arena.allocateArray<float>(1000);  (no free needed)
//   PoolAllocator / ObjectPool<T>: many objects of one size, O(1) allocate and free, no heap in the loop.
//
// FrameArena, PoolAllocator and ObjectPool are NOT thread-safe: give each thread its own, or lock.
// The tag statistics are thread-safe.

namespace stok {

// Every allocation path reports to one of these, so memory is visible per system.
enum class MemoryTag : int { Core, Platform, Render, Physics, Audio, Assets, Script, Scene, Temp, Count_ };
inline constexpr int MEMORY_TAG_COUNT = static_cast<int>(MemoryTag::Count_);
STOK_API const char *memoryTagName(MemoryTag tag); // "core", "render", ...

// Test hook: heap allocations (global operator new) made by the calling thread INSIDE the engine library, when the engine replaces
// operator new for itself (CMake STOK_COUNT_ALLOCATIONS, decision 060). The count of the program using the engine is separate; a test adds both.
STOK_API int64_t engineThreadAllocationCount();
STOK_API bool engineCountsAllocations(); // false: the engine's operator new is the standard one (the count above stays 0)

struct MemoryTagStats {
    int64_t currentBytes = 0;
    int64_t peakBytes = 0;       // highest currentBytes seen
    int64_t allocations = 0;     // ever
    int64_t liveAllocations = 0; // not yet freed
};

STOK_API void memoryTrackAlloc(MemoryTag tag, size_t bytes);
STOK_API void memoryTrackFree(MemoryTag tag, size_t bytes);
STOK_API MemoryTagStats memoryStats(MemoryTag tag);

// A std allocator that reports to a tag: std::vector<int, TrackedAllocator<int, MemoryTag::Assets>>
template <typename T, MemoryTag Tag>
struct TrackedAllocator {
    using value_type = T;
    TrackedAllocator() = default;
    template <typename U>
    TrackedAllocator(const TrackedAllocator<U, Tag> &) noexcept {}
    template <typename U>
    struct rebind {
        using other = TrackedAllocator<U, Tag>;
    };

    T *allocate(size_t count) {
        T *memory = std::allocator<T>().allocate(count);
        memoryTrackAlloc(Tag, count * sizeof(T));
        return memory;
    }
    void deallocate(T *memory, size_t count) noexcept {
        memoryTrackFree(Tag, count * sizeof(T));
        std::allocator<T>().deallocate(memory, count);
    }
    template <typename U>
    bool operator==(const TrackedAllocator<U, Tag> &) const noexcept {
        return true;
    }
};

// Linear allocator over one block, reset every frame. Allocation is a pointer bump; there is no
// free. Running out of space is a STOK_VERIFY failure (there is deliberately no heap fallback)
// and returns nullptr. In debug and development builds reset() overwrites the used part with
// 0xDD, so a pointer kept across a reset shows up quickly.
class STOK_API FrameArena {
  public:
    FrameArena(size_t capacityBytes, MemoryTag tag);
    ~FrameArena();
    FrameArena(const FrameArena &) = delete;
    FrameArena &operator=(const FrameArena &) = delete;

    // `alignment` must be a power of two.
    void *allocate(size_t bytes, size_t alignment = alignof(std::max_align_t));

    // Only trivially destructible types: the arena never runs destructors.
    template <typename T, typename... Args>
    T *create(Args &&...args) {
        static_assert(std::is_trivially_destructible_v<T>, "FrameArena never runs destructors");
        void *memory = allocate(sizeof(T), alignof(T));
        return memory ? new (memory) T(std::forward<Args>(args)...) : nullptr;
    }
    // Uninitialized storage for `count` trivial objects.
    template <typename T>
    T *allocateArray(size_t count) {
        static_assert(std::is_trivially_destructible_v<T>, "FrameArena never runs destructors");
        return static_cast<T *>(allocate(arrayBytes(count, sizeof(T)), alignof(T)));
    }

    void reset();
    size_t used() const { return offset_; }
    size_t capacity() const { return capacity_; }
    size_t peak() const { return peak_; } // highest used() before any reset
    MemoryTag tag() const { return tag_; }

  private:
    static size_t arrayBytes(size_t count, size_t elementSize);

    std::byte *block_ = nullptr;
    size_t capacity_ = 0;
    size_t offset_ = 0;
    size_t peak_ = 0;
    MemoryTag tag_;
};

// Fixed-size blocks with an O(1) free list (last freed, first reused). allocate() returns nullptr
// when every block is in use (counted in exhaustedCount()); free() reports a pointer that does not
// belong to the pool, does not point at the start of a block, or was already freed.
class STOK_API PoolAllocator {
  public:
    PoolAllocator(size_t blockSize, size_t blockAlignment, size_t blockCount, MemoryTag tag);
    ~PoolAllocator();
    PoolAllocator(const PoolAllocator &) = delete;
    PoolAllocator &operator=(const PoolAllocator &) = delete;

    void *allocate();
    void free(void *block);
    bool owns(const void *pointer) const;

    size_t blockSize() const { return blockSize_; }
    size_t blockCount() const { return blockCount_; }
    size_t liveBlocks() const { return live_; }
    size_t peakLiveBlocks() const { return peakLive_; }
    size_t exhaustedCount() const { return exhausted_; }

  private:
    std::byte *storage_ = nullptr;
    size_t stride_ = 0;
    size_t alignment_ = 16; // alignment of the storage block (needed again to free it)
    size_t blockSize_ = 0;
    size_t blockCount_ = 0;
    size_t storageBytes_ = 0;
    size_t live_ = 0;
    size_t peakLive_ = 0;
    size_t exhausted_ = 0;
    uint32_t freeHead_ = 0;
    std::vector<uint32_t> next_;  // free list: next free block index (or blockCount_ for none)
    std::vector<uint8_t> inUse_;  // 1 while a block is allocated
    MemoryTag tag_;
};

// Pool of objects of one type. Destroying a pool that still has live objects is an assertion failure.
template <typename T>
class ObjectPool {
  public:
    ObjectPool(size_t capacity, MemoryTag tag) : pool_(sizeof(T), alignof(T), capacity, tag) {}
    ~ObjectPool();

    // nullptr when the pool is full
    template <typename... Args>
    T *create(Args &&...args) {
        void *memory = pool_.allocate();
        return memory ? new (memory) T(std::forward<Args>(args)...) : nullptr;
    }
    void destroy(T *object) {
        if (object) {
            object->~T();
            pool_.free(object);
        }
    }
    const PoolAllocator &pool() const { return pool_; }

  private:
    PoolAllocator pool_;
};

STOK_API void reportLiveObjectsInPool(size_t live);

template <typename T>
ObjectPool<T>::~ObjectPool() {
    if (pool_.liveBlocks() != 0) {
        reportLiveObjectsInPool(pool_.liveBlocks());
    }
}

} // namespace stok
