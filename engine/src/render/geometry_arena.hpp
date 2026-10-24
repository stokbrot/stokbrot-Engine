#pragma once

// Task 10.2 (decision 081): the vertices and indices of all meshes live in a few big buffers (chunks) instead of two buffers per mesh. A mesh
// takes one block of a chunk (its vertices, then its indices); the vertex stage pulls from chunk address + offset, the index buffer is the
// chunk's, so consecutive draws of meshes in the same chunk need no new index-buffer bind (and a later indirect draw can use one buffer).
// Blocks are first-fit from a free list that merges neighbours; a released block is only reused once the frames that may still draw it are
// finished, and a chunk that is empty again (and not the only one) is given back. Internal to engine/src/render/.

#include "gpu/gpu_device_impl.hpp"

#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace stok {

// First-fit allocator over [0, size) with merging free ranges; the part of GeometryArena that needs no GPU (unit-tested alone).
class RangeAllocator {
  public:
    RangeAllocator() = default;
    explicit RangeAllocator(uint64_t size);
    // Offset of a block of `bytes` (a multiple of `alignment`, a power of two) or ~0 when no free range fits.
    uint64_t allocate(uint64_t bytes, uint64_t alignment);
    void free(uint64_t offset, uint64_t bytes);
    uint64_t size() const { return size_; }
    uint64_t freeBytes() const { return freeBytes_; }
    uint64_t largestFree() const;
    size_t freeRanges() const { return free_.size(); }
    bool empty() const { return freeBytes_ == size_; }
    static constexpr uint64_t NONE = ~static_cast<uint64_t>(0);

  private:
    uint64_t size_ = 0;
    uint64_t freeBytes_ = 0;
    std::map<uint64_t, uint64_t> free_; // offset -> bytes
};

class GeometryArena {
  public:
    static constexpr uint64_t ALIGNMENT = 16;            // vertices are 48 bytes, indices 4: every block starts 16-byte aligned
    static constexpr uint64_t CHUNK_BYTES = 32ull << 20; // a mesh bigger than this gets a chunk of its own size

    struct Allocation {
        uint32_t chunk = ~0u;
        uint64_t offset = 0; // bytes into the chunk
        uint64_t bytes = 0;
        bool valid() const { return chunk != ~0u; }
    };

    void create(GpuDevice &device) { device_ = &device; }
    void destroy(); // the GPU is idle

    bool allocate(uint64_t bytes, Allocation *out, std::string *error);
    bool upload(const Allocation &block, uint64_t offset, const void *data, uint64_t size, std::string *error);
    // The block is free again once the frames in flight that may still draw it are finished (see collect()).
    void release(const Allocation &block);
    // Call once per frame: merges the blocks released long enough ago and gives empty chunks back.
    void collect();

    uint64_t address(const Allocation &block) const; // GPU address of the block's first byte
    VkBuffer buffer(const Allocation &block) const;  // the chunk's buffer (the index buffer to bind)

    int64_t chunks() const;
    int64_t bytes() const;     // all chunks
    int64_t usedBytes() const; // bytes of live blocks (including those released but not yet reusable)
    int64_t blocks() const { return blocks_; }

  private:
    struct Chunk {
        GpuBufferHandle handle;
        VkBuffer buffer = VK_NULL_HANDLE;
        uint64_t address = 0;
        RangeAllocator ranges;
        uint64_t size = 0;
    };
    struct Pending {
        Allocation block;
        int64_t frame; // GpuDevice::framesSubmitted() when it was released
    };
    bool addChunk(uint64_t bytes, std::string *error);

    GpuDevice *device_ = nullptr;
    mutable std::mutex mutex_;
    std::vector<Chunk> chunks_; // a chunk that was given back keeps its (null) slot, so Allocation::chunk stays valid
    std::vector<Pending> pending_;
    int64_t blocks_ = 0;
};

} // namespace stok
