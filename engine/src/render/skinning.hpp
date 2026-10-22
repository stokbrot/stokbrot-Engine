#pragma once

// Task 7.8c (decision 055): GPU skinning as a compute pre-pass. Every skinned draw (a MeshDraw with a palette) gets a deformed copy of its
// mesh's vertices in a per-frame buffer; the draw then pulls from that copy, so the mesh, depth and shadow shaders stay as they are. The
// renderer calls begin() when it prepares the frame, add() for each skinned draw (draws of the same mesh with the same palette share one copy),
// finish() once all are known (sizes the buffers, uploads the palettes) and record() from the graph pass `skin`. Internal to engine/src/render/.

#include "gpu/gpu_device_impl.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace stok {

class Vfs;

class Skinning {
  public:
    static constexpr uint32_t MAX_JOINTS = 256;
    static constexpr uint32_t VERTEX_BYTES = 48; // 12 floats, the engine vertex

    bool create(GpuDevice &device, Vfs &vfs, std::string *error);
    void destroy(); // the GPU is idle
    bool created() const { return device_ != nullptr; }

    void begin(uint32_t slot);
    // Registers one skinned mesh instance of this frame and returns the index of its first vertex in the skinned buffer. `meshKey` and `palette` name
    // the instance: a second add with the same pair returns the same index. The palette (jointCount * 16 floats) is copied.
    uint32_t add(const void *meshKey, uint64_t sourceAddress, uint64_t skinAddress, uint32_t vertexCount, const float *palette, uint32_t jointCount);
    // Makes the buffers big enough, uploads the palettes and returns the GPU address of the skinned vertex buffer (0 when nothing is skinned).
    uint64_t finish(uint32_t slot);
    bool any() const { return !jobs_.empty(); }
    // One dispatch per instance, then a barrier that makes the result visible to the vertex stage.
    void record(VkCommandBuffer commands);

    // this frame
    int64_t instances() const { return static_cast<int64_t>(jobs_.size()); }
    int64_t vertices() const { return vertices_; }
    int64_t joints() const { return joints_; }
    uint64_t bytes() const;

  private:
    struct Job {
        const void *meshKey;
        const float *paletteKey;
        uint64_t sourceAddress;
        uint64_t skinAddress;
        uint32_t vertexCount;
        uint32_t firstVertex;
        uint32_t paletteFloat; // offset into palettes_
    };
    struct SlotBuffers {
        GpuBufferHandle palette;
        GpuBufferHandle skinned;
        uint64_t paletteCapacity = 0; // bytes
        uint64_t skinnedCapacity = 0;
        uint64_t paletteAddress = 0;
        uint64_t skinnedAddress = 0;
    };

    GpuDevice *device_ = nullptr;
    VkShaderModule module_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
    SlotBuffers slots_[GpuDevice::FRAMES_IN_FLIGHT];
    uint32_t slot_ = 0;
    std::vector<Job> jobs_;
    std::vector<float> palettes_;
    uint32_t totalVertices_ = 0;
    int64_t vertices_ = 0;
    int64_t joints_ = 0;
};

} // namespace stok
