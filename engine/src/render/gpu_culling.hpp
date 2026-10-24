#pragma once

// Task 10.3b (decision 083): frustum culling on the GPU. The renderer keeps a per-slot table of what the culling shader needs to know about each
// instance (CullSource, the same slot numbering as the instance table of render.gpu_scene), sorts the draws into buckets (one index buffer and one
// pipeline set each), and the graph pass `cull` runs one compute dispatch that appends the visible draws of every bucket to an indirect command
// list. The depth pre-pass and the lit pass then draw each bucket with one vkCmdDrawIndexedIndirectCount. Task 10.4 (decision 084) adds occlusion:
// every bucket then has two lists (list 0 = drawn last frame and inside the frustum, list 1 = the rest that the depth pyramid of list 0 does not
// hide) and a persistent per-slot history. Internal to engine/src/render/.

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
    uint32_t meshletFirst; // Task 10.6: the meshlets of the chosen index range (an index into the meshlet table), meshletCount 0 = none
    uint32_t meshletCount;
};
static_assert(sizeof(CullSource) == 64);

class GpuCulling {
  public:
    static constexpr uint32_t MAX_BUCKETS = 64;
    static constexpr uint32_t NO_BUCKET = ~0u;
    static constexpr uint32_t COMMAND_BYTES = 20; // VkDrawIndexedIndirectCommand
    static constexpr uint32_t LISTS = 2;
    static constexpr uint32_t COUNTER_WORDS = LISTS * MAX_BUCKETS + 4; // word [LISTS * MAX_BUCKETS] = slots hidden by the pyramid
    // which part of the work a record() call does
    enum class Phase : uint32_t {
        FrustumOnly = 0, // render.occlusion off: frustum test, list 0, counters and copies to the host
        Reuse = 1,       // frustum test and "drawn last frame", list 0 (first depth pre-pass)
        Occlude = 2,     // the rest against the pyramid, list 1; rewrites the history; counters and copies to the host
    };

    bool create(GpuDevice &device, Vfs &vfs, std::string *error);
    void destroy(); // the GPU is idle
    bool created() const { return device_ != nullptr; }

    // Reads the counts of the last frame that used this slot (the frame is finished) and starts a new table of `count` slots, all NO_BUCKET.
    void begin(uint32_t slot, uint32_t count);
    void set(uint32_t instance, const CullSource &source) { table_[instance] = source; }
    // The bucket sizes (commands each list can hold) are known: sizes the buffers, uploads the changed table entries and the list bases.
    void finish(const uint32_t *bucketCapacity, uint32_t bucketCount, bool captureFlags, bool occlusion, bool meshlets);
    bool any() const { return instances_ != 0; }
    // The pyramid the Occlude phase reads (sampled, VK_IMAGE_LAYOUT_GENERAL); the GPU is idle when it changes.
    void setPyramid(VkImageView view, uint32_t width, uint32_t height, uint32_t levels);
    // FrustumOnly and Reuse zero the counters first; every phase ends with the barriers that make the lists visible to the indirect draws (and
    // FrustumOnly and Occlude the counts to the host)
    void record(VkCommandBuffer commands, uint64_t drawAddress, uint64_t sceneAddress, Phase phase);

    // the indirect list of a bucket: draw `capacity` commands at commandOffset, counted by the counter at counterOffset
    VkBuffer commandBuffer() const { return slotBuffers_[slot_].commandsVk; }
    VkBuffer counterBuffer() const { return slotBuffers_[slot_].countersVk; }
    uint64_t commandOffset(uint32_t bucket, uint32_t list) const {
        return (static_cast<uint64_t>(bases_[bucket]) + (list != 0 ? totalCommands_ : 0)) * COMMAND_BYTES;
    }
    static uint64_t counterOffset(uint32_t bucket, uint32_t list) { return static_cast<uint64_t>(bucket + list * MAX_BUCKETS) * sizeof(uint32_t); }
    uint64_t sourceAddress() const { return slotBuffers_[slot_].sourcesAddress; }
    // Task 10.6: with meshlets the lists hold mesh task commands (groupCountX, 1, 1, slot, 0): the task stage finds its instance slot in word 3
    uint64_t commandAddress() const { return slotBuffers_[slot_].commandsAddress; }
    bool meshMode() const { return meshMode_; }
    // Task 10.6: three counters after the hidden count (meshlets tested, meshlets culled, triangles left) that the task stage adds to in the lit pass
    uint64_t meshletStatsAddress() const { return slotBuffers_[slot_].countersAddress + (LISTS * MAX_BUCKETS + 1) * sizeof(uint32_t); }
    // after the lit pass: copies the three meshlet counters to the host (the copy of the counters in the Occlude phase came before the lit pass)
    void recordMeshletStatsCopy(VkCommandBuffer commands);
    int64_t lastMeshletsTested() const { return lastMeshlets_[0]; }
    int64_t lastMeshletsCulled() const { return lastMeshlets_[1]; }
    int64_t lastMeshletTriangles() const { return lastMeshlets_[2]; }

    // What the last finished frame in the slot that begin() read: instances tested, drawn, and (when captured) which slots were visible.
    int64_t instances() const { return instances_; }
    int64_t lastVisible() const { return lastVisible_; }
    int64_t lastOccluded() const { return lastOccluded_; } // slots inside the frustum that the pyramid hid (occlusion only)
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
    VkPipeline occludePipeline_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkDescriptorSet pyramidSet_ = VK_NULL_HANDLE;
    uint32_t pyramidWidth_ = 0, pyramidHeight_ = 0, pyramidLevels_ = 0;
    GpuBufferHandle history_;      // Device: one uint per slot, 1 = drawn or not hidden last frame (kept between frames)
    uint64_t historyCapacity_ = 0; // bytes
    uint64_t historyAddress_ = 0;
    VkBuffer historyVk_ = VK_NULL_HANDLE;
    bool historyClear_ = false;    // new buffer: zero it before the first use
    uint32_t totalCommands_ = 0;   // commands per list
    SlotBuffers slotBuffers_[GpuDevice::FRAMES_IN_FLIGHT];
    uint32_t slot_ = 0;
    std::vector<CullSource> table_;
    uint32_t bases_[MAX_BUCKETS] = {};
    bool occlusion_ = false;
    bool meshMode_ = false;
    uint32_t bucketCount_ = 0;
    int64_t instances_ = 0;
    int64_t lastVisible_ = 0;
    int64_t lastOccluded_ = 0;
    int64_t lastMeshlets_[3] = {0, 0, 0};
    bool captureFlags_ = false;
};

} // namespace stok
