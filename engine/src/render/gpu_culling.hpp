#pragma once

// Task 10.3b (decision 083): frustum culling on the GPU. The renderer keeps a per-slot table of what the culling shader needs to know about each
// instance (CullSource, the same slot numbering as the instance table of render.gpu_scene), sorts the draws into buckets (one index buffer and one
// pipeline set each), and the graph pass `cull` runs one compute dispatch that appends the visible draws of every bucket to an indirect command
// list. The depth pre-pass and the lit pass then draw each bucket with one vkCmdDrawIndexedIndirectCount. Internal to engine/src/render/.

#include "gpu/gpu_device_impl.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace stok {

class Vfs;

// 64 bytes, mirrored by CullSource in shaders/lib/gpu_records.slang
struct CullSource {
    float boundsCenter[4]; // the mesh's box in object space
    float boundsExtent[4]; // half size
    uint64_t vertices;     // GPU address of the mesh's vertices
    uint32_t indexCount;
    uint32_t firstIndex;   // counted from the start of the bucket's index buffer
    int32_t vertexOffset;
    uint32_t bucket;       // GpuCulling::NO_BUCKET: not culled by the GPU
    uint32_t pad[2];
};
static_assert(sizeof(CullSource) == 64);

class GpuCulling {
  public:
    static constexpr uint32_t MAX_BUCKETS = 64;
    static constexpr uint32_t NO_BUCKET = ~0u;
    static constexpr uint32_t COMMAND_BYTES = 20; // VkDrawIndexedIndirectCommand

    bool create(GpuDevice &device, Vfs &vfs, std::string *error);
    void destroy(); // the GPU is idle
    bool created() const { return device_ != nullptr; }

    // Reads the counts of the last frame that used this slot (the frame is finished) and starts a new table of `count` slots, all NO_BUCKET.
    void begin(uint32_t slot, uint32_t count);
    void set(uint32_t instance, const CullSource &source) { table_[instance] = source; }
    // The bucket sizes (commands each list can hold) are known: sizes the buffers, uploads the changed table entries and the list bases.
    void finish(const uint32_t *bucketCapacity, uint32_t bucketCount, bool captureFlags);
    bool any() const { return instances_ != 0; }
    // zero the counters, one dispatch, then the barriers that make the lists visible to the indirect draws (and the counts to the host)
    void record(VkCommandBuffer commands, uint64_t drawAddress, uint64_t sceneAddress);

    // the indirect list of a bucket: draw `capacity` commands at commandOffset, counted by the counter at counterOffset
    VkBuffer commandBuffer() const { return slotBuffers_[slot_].commandsVk; }
    VkBuffer counterBuffer() const { return slotBuffers_[slot_].countersVk; }
    uint64_t commandOffset(uint32_t bucket) const { return static_cast<uint64_t>(bases_[bucket]) * COMMAND_BYTES; }
    static uint64_t counterOffset(uint32_t bucket) { return static_cast<uint64_t>(bucket) * sizeof(uint32_t); }
    uint64_t sourceAddress() const { return slotBuffers_[slot_].sourcesAddress; }

    // What the last finished frame in the slot that begin() read: instances tested, drawn, and (when captured) which slots were visible.
    int64_t instances() const { return instances_; }
    int64_t lastVisible() const { return lastVisible_; }
    // After a wait for the GPU: the flags (one byte per slot, 1 = visible) of the frame submitted last in `slot`; false when none were captured.
    bool readFlags(uint32_t slot, std::vector<uint8_t> *out) const;
    uint64_t bytes() const;

  private:
    struct SlotBuffers {
        GpuBufferHandle sources;   // Upload: the table
        GpuBufferHandle bases;     // Upload: the first command of every bucket
        GpuBufferHandle commands;  // Device
        GpuBufferHandle counters;  // Device
        GpuBufferHandle flags;     // Device: one uint per slot (captured frames only)
        GpuBufferHandle countsHost;  // Readback: the counters of the frame
        GpuBufferHandle flagsHost;   // Readback
        VkBuffer commandsVk = VK_NULL_HANDLE;
        VkBuffer countersVk = VK_NULL_HANDLE;
        VkBuffer flagsVk = VK_NULL_HANDLE;
        VkBuffer countsHostVk = VK_NULL_HANDLE;
        VkBuffer flagsHostVk = VK_NULL_HANDLE;
        uint64_t sourcesCapacity = 0;   // bytes
        uint64_t commandsCapacity = 0;
        uint64_t flagsCapacity = 0;
        uint64_t sourcesAddress = 0;
        uint64_t basesAddress = 0;
        uint64_t commandsAddress = 0;
        uint64_t countersAddress = 0;
        uint64_t flagsAddress = 0;
        std::vector<CullSource> mirror; // what the Upload buffer holds, to write only the changed entries
        uint32_t bucketCount = 0;       // of the frame that used the slot last (its counts are read by begin())
        bool countsPending = false;
        bool flagsCaptured = false;
    };

    GpuBufferHandle makeBuffer(uint64_t bytes, GpuBufferUsage usage, GpuMemoryLocation location, const char *what, uint32_t slot, VkBuffer *vk,
                               uint64_t *address);

    GpuDevice *device_ = nullptr;
    VkShaderModule module_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
    SlotBuffers slotBuffers_[GpuDevice::FRAMES_IN_FLIGHT];
    uint32_t slot_ = 0;
    std::vector<CullSource> table_;
    uint32_t bases_[MAX_BUCKETS] = {};
    uint32_t bucketCount_ = 0;
    int64_t instances_ = 0;
    int64_t lastVisible_ = 0;
    bool captureFlags_ = false;
};

} // namespace stok
