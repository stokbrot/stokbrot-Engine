#include "render/geometry_arena.hpp"

#include "stok/core/assert.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"

#include <algorithm>
#include <format>

STOK_DECLARE_LOG_CATEGORY(Render)

namespace stok {

RangeAllocator::RangeAllocator(uint64_t size) : size_(size), freeBytes_(size) {
    if (size > 0) {
        free_[0] = size;
    }
}

uint64_t RangeAllocator::allocate(uint64_t bytes, uint64_t alignment) {
    STOK_ASSERT(alignment != 0 && (alignment & (alignment - 1)) == 0, "alignment {} is not a power of two", alignment);
    bytes = (bytes + alignment - 1) & ~(alignment - 1);
    if (bytes == 0) {
        return NONE;
    }
    for (auto it = free_.begin(); it != free_.end(); ++it) {
        const uint64_t start = (it->first + alignment - 1) & ~(alignment - 1);
        const uint64_t end = it->first + it->second;
        if (start + bytes > end) {
            continue;
        }
        const uint64_t rangeStart = it->first;
        free_.erase(it);
        if (start > rangeStart) {
            free_[rangeStart] = start - rangeStart;
        }
        if (start + bytes < end) {
            free_[start + bytes] = end - (start + bytes);
        }
        freeBytes_ -= bytes;
        return start;
    }
    return NONE;
}

void RangeAllocator::free(uint64_t offset, uint64_t bytes) { // `bytes` as allocate() rounded them
    freeBytes_ += bytes; // counted before the merges below grow `bytes`
    STOK_ASSERT(bytes > 0 && offset + bytes <= size_, "freeing [{}, {}) outside the {} byte range", offset, offset + bytes, size_);
    auto next = free_.lower_bound(offset);
    STOK_ASSERT(next == free_.end() || offset + bytes <= next->first, "block at {} overlaps a free range (freed twice?)", offset);
    if (next != free_.begin()) {
        auto previous = std::prev(next);
        STOK_ASSERT(previous->first + previous->second <= offset, "block at {} overlaps a free range (freed twice?)", offset);
        if (previous->first + previous->second == offset) { // merge with the free range before
            offset = previous->first;
            bytes += previous->second;
            free_.erase(previous);
        }
    }
    if (next != free_.end() && offset + bytes == next->first) { // ... and the one after
        bytes += next->second;
        free_.erase(next);
    }
    free_[offset] = bytes;
}

uint64_t RangeAllocator::largestFree() const {
    uint64_t largest = 0;
    for (const auto &[offset, bytes] : free_) {
        largest = std::max(largest, bytes);
    }
    return largest;
}


bool GeometryArena::addChunk(uint64_t bytes, std::string *error) {
    STOK_PROFILE_ZONE("GeometryArena addChunk");
    GpuBufferDesc desc;
    desc.size = std::max(bytes, CHUNK_BYTES);
    desc.usage = GpuBufferUsage::DeviceAddress | GpuBufferUsage::Index | GpuBufferUsage::TransferDst;
    desc.tag = GpuMemoryTag::Geometry;
    desc.name = std::format("mesh.arena.{}", chunks_.size());
    Chunk chunk;
    chunk.handle = device_->createBuffer(desc, error);
    if (chunk.handle.isNull()) {
        return false;
    }
    GpuDevice::Impl &gpu = gpuInternal(*device_);
    {
        std::lock_guard lock(gpu.resourceMutex);
        chunk.buffer = gpu.buffers.get(chunk.handle)->buffer;
    }
    chunk.address = device_->bufferAddress(chunk.handle);
    chunk.size = desc.size;
    chunk.ranges = RangeAllocator(desc.size);
    // a given-back slot is reused before the list grows
    for (Chunk &slot : chunks_) {
        if (slot.handle.isNull()) {
            slot = std::move(chunk);
            return true;
        }
    }
    chunks_.push_back(std::move(chunk));
    STOK_LOG_INFO(Render, "mesh arena: chunk {} of {} bytes", chunks_.size() - 1, desc.size);
    return true;
}

bool GeometryArena::allocate(uint64_t bytes, Allocation *out, std::string *error) {
    STOK_PROFILE_ZONE("GeometryArena allocate");
    std::lock_guard lock(mutex_);
    const uint64_t rounded = (bytes + ALIGNMENT - 1) & ~(ALIGNMENT - 1);
    for (int attempt = 0; attempt < 2; ++attempt) {
        for (uint32_t i = 0; i < chunks_.size(); ++i) {
            if (chunks_[i].handle.isNull()) {
                continue;
            }
            const uint64_t offset = chunks_[i].ranges.allocate(rounded, ALIGNMENT);
            if (offset != RangeAllocator::NONE) {
                *out = {i, offset, rounded};
                ++blocks_;
                return true;
            }
        }
        if (attempt == 0 && !addChunk(rounded, error)) {
            return false;
        }
    }
    if (error) {
        *error = "the mesh arena has no room (internal error)";
    }
    return false;
}

bool GeometryArena::upload(const Allocation &block, uint64_t offset, const void *data, uint64_t size, std::string *error) {
    STOK_ASSERT(block.valid() && offset + size <= block.bytes, "upload of {} bytes at {} is outside the {} byte block", size, offset, block.bytes);
    GpuBufferHandle handle;
    {
        std::lock_guard lock(mutex_);
        handle = chunks_[block.chunk].handle;
    }
    return device_->uploadToBuffer(handle, block.offset + offset, data, size, error);
}

void GeometryArena::release(const Allocation &block) {
    if (!block.valid()) {
        return;
    }
    std::lock_guard lock(mutex_);
    pending_.push_back({block, device_->framesSubmitted()});
    --blocks_;
}

void GeometryArena::collect() {
    STOK_PROFILE_ZONE("GeometryArena collect");
    if (device_ == nullptr) {
        return; // a renderer without a vfs never creates it
    }
    std::lock_guard lock(mutex_);
    const int64_t now = device_->framesSubmitted();
    size_t kept = 0;
    for (const Pending &entry : pending_) {
        if (now < entry.frame + static_cast<int64_t>(GpuDevice::FRAMES_IN_FLIGHT) + 1) {
            pending_[kept++] = entry; // a frame in flight may still draw it
            continue;
        }
        chunks_[entry.block.chunk].ranges.free(entry.block.offset, entry.block.bytes);
    }
    pending_.resize(kept);
    int64_t alive = 0;
    for (const Chunk &chunk : chunks_) {
        alive += chunk.handle.isNull() ? 0 : 1;
    }
    for (Chunk &chunk : chunks_) {
        if (!chunk.handle.isNull() && alive > 1 && chunk.ranges.empty()) {
            device_->retireBuffer(chunk.handle);
            chunk = Chunk{};
            --alive;
        }
    }
}

uint64_t GeometryArena::address(const Allocation &block) const {
    std::lock_guard lock(mutex_);
    return chunks_[block.chunk].address + block.offset;
}

VkBuffer GeometryArena::buffer(const Allocation &block) const {
    std::lock_guard lock(mutex_);
    return chunks_[block.chunk].buffer;
}

int64_t GeometryArena::chunks() const {
    std::lock_guard lock(mutex_);
    return std::count_if(chunks_.begin(), chunks_.end(), [](const Chunk &chunk) { return !chunk.handle.isNull(); });
}

int64_t GeometryArena::bytes() const {
    std::lock_guard lock(mutex_);
    int64_t total = 0;
    for (const Chunk &chunk : chunks_) {
        total += static_cast<int64_t>(chunk.size);
    }
    return total;
}

int64_t GeometryArena::usedBytes() const {
    std::lock_guard lock(mutex_);
    int64_t total = 0;
    for (const Chunk &chunk : chunks_) {
        total += static_cast<int64_t>(chunk.size - chunk.ranges.freeBytes());
    }
    return total;
}

void GeometryArena::destroy() {
    std::lock_guard lock(mutex_);
    if (device_ == nullptr) {
        return;
    }
    for (Chunk &chunk : chunks_) {
        device_->destroyBuffer(chunk.handle);
    }
    chunks_.clear();
    pending_.clear();
    blocks_ = 0;
}

} // namespace stok
