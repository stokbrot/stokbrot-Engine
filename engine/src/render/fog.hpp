#pragma once

// Task 11.10 (decision 106): volumetric fog. Owns the froxel volumes (160 x 90 x 64 RGBA16F, 2D
// arrays with one layer per depth slice: the GPU layer has no 3D images), the two compute pipelines
// of shaders/fog.slang and two descriptor sets (one per history parity). `scatter[2]` hold the
// density and in-scattering of each voxel and ping-pong as history; `integrated` is the
// front-to-back integral the lit shader and the sky read (set 2, binding 12). The renderer declares
// `integrated` to the render graph (written as storage by the pass `fog_integrate`, sampled by the
// scene pass) and calls recordScatter() and recordIntegrate() from the graph passes. Created the
// first frame fog is on; nothing exists while it is off. Internal to engine/src/render/.

#include "gpu/gpu_device_impl.hpp"

#include <string>

namespace stok {

class Vfs;

class Fog {
public:
    static constexpr uint32_t WIDTH = 160;
    static constexpr uint32_t HEIGHT = 90;
    static constexpr uint32_t DEPTH = 64;

    struct Push {            // shaders/fog.slang
        uint64_t scene;      // the scene record (SceneGpu)
        uint64_t lights;     // the light array behind it
        float jitter;        // offset of the samples inside a voxel in slices (-0.5 .. 0.5)
        float historyWeight; // 0 = the history is not usable (first frame, a cut, a frame without
                             // fog before)
        uint32_t lightCount;
        uint32_t pad0 = 0;
    };
    static_assert(sizeof(Push) == 32);

    // The shadow cascades (array view, depth-read layout), their comparison sampler, the irradiance
    // cube (shader-read layout) and a linear clamp sampler.
    bool create(GpuDevice &device, Vfs &vfs, VkImageView shadowArray, VkSampler shadowSampler,
                VkImageView irradianceCube, VkSampler linearSampler, std::string *error);
    void destroy(); // the GPU is idle
    bool created() const { return device_ != nullptr; }
    // The scatter pass of this frame: switches the history parity, so call it exactly once per
    // frame that runs the fog.
    void recordScatter(VkCommandBuffer commands, const Push &push);
    // The integration over the scatter pass's result; `integrated` is in GENERAL (the graph put it
    // there).
    void recordIntegrate(VkCommandBuffer commands);

    VkImage integratedImage() const { return integratedImage_; }
    VkImageView integratedView() const { return integratedView_; }
    uint64_t bytes() const { return bytes_; }

private:
    GpuDevice *device_ = nullptr;
    GpuImageHandle scatter_[2], integrated_;
    VkImage scatterImage_[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
    VkImage integratedImage_ = VK_NULL_HANDLE;
    VkImageView scatterView_[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
    VkImageView integratedView_ = VK_NULL_HANDLE;
    VkShaderModule module_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkDescriptorSet sets_[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
    VkPipeline scatterPipeline_ = VK_NULL_HANDLE;
    VkPipeline integratePipeline_ = VK_NULL_HANDLE;
    uint32_t parity_ = 0; // the scatter image the last recordScatter wrote
    bool layoutsReady_ = false;
    uint64_t bytes_ = 0;

    bool makeImage(GpuImageHandle *handle, VkImage *image, VkImageView *view, const char *name,
                   std::string *error);
};

} // namespace stok
