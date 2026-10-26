#pragma once

// Task 11.4 (decision 095): clustered lights. A froxel grid of 16 x 9 x 24 clusters (exponential depth slices) in the camera's view; the graph pass
// `light_clusters` (shaders/light_clusters.slang, one thread per cluster) lists the lights that touch each cluster (at most MAX_PER_CLUSTER, the
// directional ones first) and the lit shader loops over the list of its fragment's cluster instead of over every light. Every frame slot owns its
// lists (counts and indices, in video memory) and a small host-visible counter block the pass writes; the counters of a slot are read when the slot is
// prepared again (two frames late, like the overdraw counter). The addresses go to the shaders in SceneGpu. Internal to engine/src/render/.

#include "gpu/gpu_device_impl.hpp"

#include <array>
#include <cstdint>
#include <string>

namespace stok {

class Vfs;

class LightClusters {
  public:
    static constexpr uint32_t TILES_X = 16;
    static constexpr uint32_t TILES_Y = 9;
    static constexpr uint32_t SLICES = 24;
    static constexpr uint32_t CLUSTERS = TILES_X * TILES_Y * SLICES;
    static constexpr uint32_t MAX_PER_CLUSTER = 64;
    static constexpr uint32_t MAX_DECALS_PER_CLUSTER = 16; // = MAX_DECALS_PER_CLUSTER of renderer.hpp (asserted in renderer.cpp)

    struct Counters { // what the pass counted in one frame
        uint32_t overflow = 0;      // lights wanted by a cluster that did not fit (summed over the clusters)
        uint32_t maxPerCluster = 0; // the most lights one cluster wanted (may be over MAX_PER_CLUSTER)
        uint32_t active = 0;        // clusters with at least one light
        uint32_t entries = 0;       // light indices written, all clusters
        // Task 11.5: the same for the decal lists (MAX_DECALS_PER_CLUSTER per cluster)
        uint32_t decalOverflow = 0;
        uint32_t decalMaxPerCluster = 0;
        uint32_t decalActive = 0;
        uint32_t decalEntries = 0;
    };
    struct Addresses {
        uint64_t counts = 0;
        uint64_t indices = 0;
        uint64_t decalCounts = 0;
        uint64_t decalIndices = 0;
    };

    bool create(GpuDevice &device, Vfs &vfs, std::string *error);
    void destroy(); // the GPU is idle
    bool created() const { return device_ != nullptr; }

    // The slot's lists exist (made on first use) and its counters are zeroed; the counters of its previous use are read first into lastCounters().
    // False when the buffers cannot be made.
    bool prepare(uint32_t slot, Addresses *out);
    // Records the compute pass and the barrier that makes the lists visible to the fragment stage (and the counters to the host).
    void record(VkCommandBuffer commands, uint32_t slot, uint64_t sceneAddress, uint64_t lightsAddress, uint32_t lightCount);
    // (the decals are found through SceneGpu::decalInfo / decals; with none the pass lists no decal)

    const Counters &lastCounters() const { return lastCounters_; }
    uint64_t bytes() const { return bytes_; }

    // The depth range of a perspective camera from its viewProjection (column-major, reversed-Z, depth 0..1); false for an orthographic or
    // degenerate one. The range is only where the slices are densest: the first and last slice reach to 0 and infinity.
    static bool depthRange(const float *viewProjection, float *nearOut, float *farOut);

  private:
    struct Slot {
        GpuBufferHandle counts;
        GpuBufferHandle indices;
        GpuBufferHandle decalCounts;
        GpuBufferHandle decalIndices;
        GpuBufferHandle stats;
        Addresses addresses;
        uint64_t statsAddress = 0;
        bool pending = false; // the last frame of this slot ran the pass: read the counters when the slot is prepared again
    };
    GpuDevice *device_ = nullptr;
    VkShaderModule module_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
    std::array<Slot, GpuDevice::FRAMES_IN_FLIGHT> slots_;
    Counters lastCounters_;
    uint64_t bytes_ = 0;
};

} // namespace stok
