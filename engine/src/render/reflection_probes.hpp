#pragma once

// Task 11.8a (decision 100): the GPU side of the reflection probes. Owns the probe cube map array (MAX_PROBES cubes of SIZE x SIZE with SPECULAR_MIPS
// mips, mip m holding the GGX-prefiltered radiance at roughness m / (SPECULAR_MIPS - 1), like the environment's specular map) and the compute
// pipelines that fill a slot from six rendered faces: the faces become a scratch cube with a mip chain, which the shaders of shaders/ibl.slang
// (csDownsample, csSpecular) prefilter into the slot. Nothing exists until ensure() is called (the first bake). The array stays in
// VK_IMAGE_LAYOUT_GENERAL for good; the renderer's frames never write it, so only the bake (the GPU is idle then) changes it.
// Internal to engine/src/render/ (it uses the GPU device's Vulkan objects).

#include "gpu/gpu_device_impl.hpp"

#include <span>
#include <string>
#include <vector>

namespace stok {

class Vfs;

class ReflectionProbes {
  public:
    static constexpr uint32_t MAX_PROBES = 8;
    static constexpr uint32_t SIZE = 128;
    static constexpr uint32_t SPECULAR_MIPS = 8;
    static constexpr uint32_t SPECULAR_SAMPLES = 256;
    static constexpr uint32_t MIN_FACE = 32;
    static constexpr uint32_t MAX_FACE = 512;

    // Makes the array, its views, the pipelines and the descriptor sets (once; later calls return true at once).
    bool ensure(GpuDevice &device, Vfs &vfs, std::string *error);
    void destroy(); // the GPU is idle
    bool created() const { return device_ != nullptr; }
    uint64_t bytes() const { return bytes_; }

    // What the lit shader binds (set 2, binding 9): a cube array view of every probe and mip, layout GENERAL.
    VkImageView arrayView() const { return arrayCube_; }
    VkSampler sampler() const { return sampler_; }

    // Fills probe `slot` from six faces (+X -X +Y -Y +Z -Z, each size x size RGBA floats as the renderer's HDR readback holds them: linear, row 0 at the
    // top, rendered with the normal look-at, so every face is mirrored here to the cube map's texel convention). The GPU must be idle.
    bool bake(uint32_t slot, uint32_t size, const std::vector<float> *faces[6], std::string *error);

    // One mip of a slot as six faces of RGBA floats (for tests); waits for the GPU.
    bool readMap(uint32_t slot, uint32_t mip, std::vector<float> *rgba, uint32_t *size, std::string *error);

  private:
    GpuDevice *device_ = nullptr;
    GpuImageHandle array_;
    VkImage arrayImage_ = VK_NULL_HANDLE;
    GpuImageHandle scratch_;
    VkImage scratchImage_ = VK_NULL_HANDLE;
    uint32_t scratchSize_ = 0;
    uint32_t scratchMips_ = 0;
    std::vector<VkImageView> views_;        // the views of the array (kept until destroy)
    std::vector<VkImageView> scratchViews_; // the views of the scratch cube (replaced when its size changes)
    VkImageView arrayCube_ = VK_NULL_HANDLE;
    VkImageView arrayStorage_[MAX_PROBES][SPECULAR_MIPS] = {};
    VkImageView scratchStorage_[10] = {};
    VkImageView scratchLevelCube_[10] = {};
    VkImageView scratchCube_ = VK_NULL_HANDLE;
    VkSampler sampler_ = VK_NULL_HANDLE;
    VkShaderModule module_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkPipeline downsamplePipeline_ = VK_NULL_HANDLE;
    VkPipeline specularPipeline_ = VK_NULL_HANDLE;
    VkDescriptorSet downsampleSets_[10] = {};
    VkDescriptorSet specularSets_[SPECULAR_MIPS] = {};
    uint64_t bytes_ = 0;

    VkImageView view(GpuImageHandle image, GpuViewKind kind, uint32_t baseMip, uint32_t mips, uint32_t baseLayer, uint32_t layers, const std::string &name,
                     std::vector<VkImageView> *into, std::string *error);
    bool makeScratch(uint32_t size, std::string *error);
    void destroyScratch();
    void writeSet(VkDescriptorSet set, VkImageView storage, VkImageView sampledCube);
};

} // namespace stok
