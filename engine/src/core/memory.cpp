#include "stok/core/memory.hpp"

#include "stok/core/assert.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <limits>

namespace stok {

namespace {

struct TagCounters {
    std::atomic<int64_t> current{0};
    std::atomic<int64_t> peak{0};
    std::atomic<int64_t> allocations{0};
    std::atomic<int64_t> live{0};
};

std::array<TagCounters, MEMORY_TAG_COUNT> &counters() {
    static std::array<TagCounters, MEMORY_TAG_COUNT> instance;
    return instance;
}

constexpr size_t ARENA_BASE_ALIGNMENT = 64; // a cache line

bool isPowerOfTwo(size_t value) { return value != 0 && (value & (value - 1)) == 0; }

size_t alignUp(size_t value, size_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }

} // namespace

const char *memoryTagName(MemoryTag tag) {
    switch (tag) {
    case MemoryTag::Core: return "core";
    case MemoryTag::Platform: return "platform";
    case MemoryTag::Render: return "render";
    case MemoryTag::Physics: return "physics";
    case MemoryTag::Audio: return "audio";
    case MemoryTag::Assets: return "assets";
    case MemoryTag::Script: return "script";
    case MemoryTag::Scene: return "scene";
    case MemoryTag::Temp: return "temp";
    case MemoryTag::Count_: break;
    }
    return "?";
}

void memoryTrackAlloc(MemoryTag tag, size_t bytes) {
    TagCounters &c = counters()[static_cast<size_t>(tag)];
    const int64_t now = c.current.fetch_add(static_cast<int64_t>(bytes)) + static_cast<int64_t>(bytes);
    int64_t peak = c.peak.load();
    while (now > peak && !c.peak.compare_exchange_weak(peak, now)) {
    }
    ++c.allocations;
    ++c.live;
}

void memoryTrackFree(MemoryTag tag, size_t bytes) {
    TagCounters &c = counters()[static_cast<size_t>(tag)];
    const int64_t now = c.current.fetch_sub(static_cast<int64_t>(bytes)) - static_cast<int64_t>(bytes);
    STOK_ASSERT(now >= 0, "memory tag '{}' freed more bytes than were allocated", memoryTagName(tag));
    --c.live;
}

MemoryTagStats memoryStats(MemoryTag tag) {
    const TagCounters &c = counters()[static_cast<size_t>(tag)];
    return {c.current.load(), c.peak.load(), c.allocations.load(), c.live.load()};
}

// --- FrameArena ---------------------------------------------------------------------------------

FrameArena::FrameArena(size_t capacityBytes, MemoryTag tag) : capacity_(capacityBytes), tag_(tag) {
    STOK_VERIFY(capacityBytes > 0, "a FrameArena needs a capacity greater than zero");
    if (capacityBytes == 0) {
        capacity_ = 1;
    }
    block_ = static_cast<std::byte *>(::operator new(capacity_, std::align_val_t{ARENA_BASE_ALIGNMENT}));
    memoryTrackAlloc(tag_, capacity_);
}

FrameArena::~FrameArena() {
    ::operator delete(block_, std::align_val_t{ARENA_BASE_ALIGNMENT});
    memoryTrackFree(tag_, capacity_);
}

size_t FrameArena::arrayBytes(size_t count, size_t elementSize) {
    if (elementSize != 0 && count > std::numeric_limits<size_t>::max() / elementSize) {
        return std::numeric_limits<size_t>::max(); // allocate() reports it as an overflow
    }
    return count * elementSize;
}

void *FrameArena::allocate(size_t bytes, size_t alignment) {
    const bool validAlignment = isPowerOfTwo(alignment);
    STOK_VERIFY(validAlignment, "FrameArena alignment must be a power of two, got {}", alignment);
    if (!validAlignment) {
        return nullptr;
    }
    const uintptr_t base = reinterpret_cast<uintptr_t>(block_);
    const size_t alignedOffset = alignUp(base + offset_, alignment) - base;
    // written as a subtraction so that a huge `bytes` cannot wrap around
    const bool fits = alignedOffset <= capacity_ && bytes <= capacity_ - alignedOffset;
    STOK_VERIFY(fits, "frame arena overflow: {} bytes (alignment {}) requested, {} of {} bytes used", bytes,
                alignment, offset_, capacity_);
    if (!fits) {
        return nullptr;
    }
    offset_ = alignedOffset + bytes;
    peak_ = std::max(peak_, offset_);
    return block_ + alignedOffset;
}

void FrameArena::reset() {
#if STOK_ASSERTS_ENABLED
    std::memset(block_, 0xDD, offset_); // make use-after-reset visible
#endif
    offset_ = 0;
}

// --- PoolAllocator ------------------------------------------------------------------------------

PoolAllocator::PoolAllocator(size_t blockSize, size_t blockAlignment, size_t blockCount, MemoryTag tag)
    : blockSize_(blockSize), blockCount_(blockCount), tag_(tag) {
    const bool valid = blockSize > 0 && blockCount > 0 && blockCount < std::numeric_limits<uint32_t>::max() &&
                       isPowerOfTwo(blockAlignment);
    STOK_VERIFY(valid, "invalid pool: block size {}, alignment {}, block count {}", blockSize, blockAlignment,
                blockCount);
    if (!valid) {
        blockSize_ = 1;
        blockCount_ = 1;
        blockAlignment = 1;
    }
    stride_ = alignUp(blockSize_, blockAlignment);
    storageBytes_ = stride_ * blockCount_;
    storage_ = static_cast<std::byte *>(::operator new(storageBytes_, std::align_val_t{std::max<size_t>(blockAlignment, 16)}));
    memoryTrackAlloc(tag_, storageBytes_);

    next_.resize(blockCount_);
    inUse_.assign(blockCount_, 0);
    for (size_t i = 0; i < blockCount_; ++i) {
        next_[i] = static_cast<uint32_t>(i + 1); // the last one points at blockCount_: "none"
    }
    freeHead_ = 0;
    alignment_ = std::max<size_t>(blockAlignment, 16);
}

PoolAllocator::~PoolAllocator() {
    ::operator delete(storage_, std::align_val_t{alignment_});
    memoryTrackFree(tag_, storageBytes_);
}

bool PoolAllocator::owns(const void *pointer) const {
    const auto address = reinterpret_cast<uintptr_t>(pointer);
    const auto begin = reinterpret_cast<uintptr_t>(storage_);
    return address >= begin && address < begin + storageBytes_;
}

void *PoolAllocator::allocate() {
    if (freeHead_ == blockCount_) {
        ++exhausted_;
        return nullptr;
    }
    const uint32_t index = freeHead_;
    freeHead_ = next_[index];
    inUse_[index] = 1;
    ++live_;
    peakLive_ = std::max(peakLive_, live_);
    return storage_ + static_cast<size_t>(index) * stride_;
}

void PoolAllocator::free(void *block) {
    if (!block) {
        return;
    }
    const bool belongs = owns(block);
    STOK_VERIFY(belongs, "pool free: pointer does not belong to this pool");
    if (!belongs) {
        return;
    }
    const size_t offset = static_cast<size_t>(static_cast<std::byte *>(block) - storage_);
    const bool atBlockStart = offset % stride_ == 0;
    STOK_VERIFY(atBlockStart, "pool free: pointer is inside a block, not at its start");
    if (!atBlockStart) {
        return;
    }
    const uint32_t index = static_cast<uint32_t>(offset / stride_);
    const bool wasInUse = inUse_[index] != 0;
    STOK_VERIFY(wasInUse, "pool free: block {} was already freed (double free)", index);
    if (!wasInUse) {
        return;
    }
    inUse_[index] = 0;
    next_[index] = freeHead_;
    freeHead_ = index;
    --live_;
}

void reportLiveObjectsInPool(size_t live) {
    STOK_ASSERT(false, "ObjectPool destroyed with {} live object(s)", live);
    (void)live;
}

} // namespace stok
