#pragma once

// Task 5.7 (decision 036): the GPU side of the environment lighting. Owns the four precomputed maps (environment cube with its mip chain, diffuse
// irradiance, GGX-prefiltered specular, BRDF lookup table), the compute pipelines that fill them and the optional HDRI texture, and records the
// bake into the render graph's `ibl` pass. The renderer decides when (needsCompute) and wires the views into the lit shader's descriptor set.
// Internal to engine/src/render/ (it uses the GPU device's Vulkan objects).

#include "gpu/gpu_device_impl.hpp"
#include "stok/render/renderer.hpp"

#include <string>
#include <vector>

namespace stok {

class Vfs;

class Environment {
  public:
    static constexpr uint32_t ENV_SIZE = 256;       // side of the environment cube; its mips go down to 1 x 1
    static constexpr uint32_t ENV_MIPS = 9;
    static constexpr uint32_t IRRADIANCE_SIZE = 32;
    static constexpr uint32_t SPECULAR_SIZE = 128;  // mip m holds roughness m / (SPECULAR_MIPS - 1)
    static constexpr uint32_t SPECULAR_MIPS = 8;
    static constexpr uint32_t BRDF_SIZE = 128;      // x: N.V, y: roughness
    static constexpr uint32_t IRRADIANCE_SOURCE_LOD = 2;
    static constexpr uint32_t SPECULAR_SAMPLES = 256;
    static constexpr uint32_t BRDF_SAMPLES = 512;

    bool create(GpuDevice &device, Vfs &vfs, std::string *error);
    void destroy(); // the GPU is idle

    // What the settings mean for the bake: Off (and an HDRI mode without an image) bake a black environment once, so the maps are always valid
    // to bind; the lit shader ignores them then.
    static EnvironmentMode effectiveMode(const EnvironmentSettings &settings);
    // True when the maps do not hold what `settings` describe (never baked, or sky/colour/HDRI changed). Intensity and the background flag never do.
    bool needsCompute(const EnvironmentSettings &settings) const;
    // Uploads a new HDRI if the settings name one (waits for the GPU when it replaces an old one). Outside any command buffer.
    bool prepare(const EnvironmentSettings &settings, std::string *error);
    // Records the whole bake: every image is in VK_IMAGE_LAYOUT_GENERAL when this is called and when it returns. Takes the settings prepare() saw.
    void record(VkCommandBuffer commands, const EnvironmentSettings &settings);

    // Reads one mip of a map back (waits for the GPU). The maps must be in the shader-read layout, which they are after a lit frame.
    bool readMap(EnvironmentMap map, uint32_t mip, std::vector<float> *rgba, uint32_t *size, std::string *error);

    int64_t recomputes() const { return recomputes_; }
    uint64_t bytes() const { return bytes_; }
    bool baked() const { return baked_; }

    // What the lit and sky shaders bind (set 2, bindings 3 to 7)
    VkImageView irradianceCube() const { return irradianceCube_; }
    VkImageView specularCube() const { return specularCube_; }
    VkImageView brdfView() const { return brdfView_; }
    VkImageView environmentCube() const { return environmentCube_; }
    VkSampler sampler() const { return sampler_; }
    // The images as the render graph sees them
    VkImage environmentImage() const { return environmentImage_; }
    VkImage irradianceImage() const { return irradianceImage_; }
    VkImage specularImage() const { return specularImage_; }
    VkImage brdfImage() const { return brdfImage_; }

  private:
    struct Key {
        EnvironmentMode mode = EnvironmentMode::Off;
        float sun[3] = {0, 0, 0};
        float color[3] = {0, 0, 0};
        const HdrImage *hdri = nullptr;
        bool operator==(const Key &other) const;
    };
    static Key keyOf(const EnvironmentSettings &settings);

    GpuDevice *device_ = nullptr;
    GpuImageHandle environment_, irradiance_, specular_, brdf_, equirect_;
    VkImage environmentImage_ = VK_NULL_HANDLE;
    VkImage irradianceImage_ = VK_NULL_HANDLE;
    VkImage specularImage_ = VK_NULL_HANDLE;
    VkImage brdfImage_ = VK_NULL_HANDLE;
    std::vector<VkImageView> views_; // every view made below, destroyed together
    VkImageView environmentStorage_[ENV_MIPS] = {};
    VkImageView environmentLevelCube_[ENV_MIPS] = {};
    VkImageView environmentCube_ = VK_NULL_HANDLE;
    VkImageView irradianceStorage_ = VK_NULL_HANDLE;
    VkImageView irradianceCube_ = VK_NULL_HANDLE;
    VkImageView specularStorage_[SPECULAR_MIPS] = {};
    VkImageView specularCube_ = VK_NULL_HANDLE;
    VkImageView brdfStorage_ = VK_NULL_HANDLE;
    VkImageView brdfView_ = VK_NULL_HANDLE;
    VkImageView equirectView_ = VK_NULL_HANDLE;
    VkSampler sampler_ = VK_NULL_HANDLE;
    VkShaderModule module_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkPipeline environmentPipeline_ = VK_NULL_HANDLE;
    VkPipeline downsamplePipeline_ = VK_NULL_HANDLE;
    VkPipeline irradiancePipeline_ = VK_NULL_HANDLE;
    VkPipeline specularPipeline_ = VK_NULL_HANDLE;
    VkPipeline brdfPipeline_ = VK_NULL_HANDLE;
    VkDescriptorSet environmentSet_ = VK_NULL_HANDLE;
    VkDescriptorSet downsampleSets_[ENV_MIPS - 1] = {};
    VkDescriptorSet irradianceSet_ = VK_NULL_HANDLE;
    VkDescriptorSet specularSets_[SPECULAR_MIPS] = {};
    VkDescriptorSet brdfSet_ = VK_NULL_HANDLE;
    Key key_;
    bool baked_ = false;     // the maps hold `key_`
    bool brdfBaked_ = false; // the lookup table does not depend on the settings: baked once
    int64_t recomputes_ = 0;
    uint64_t bytes_ = 0;

    bool makeViews(std::string *error);
    VkImageView view(GpuImageHandle image, GpuViewKind kind, uint32_t baseMip, uint32_t mips, uint32_t layers, const std::string &name, std::string *error);
    void writeSet(VkDescriptorSet set, VkImageView storage, VkImageView sampledCube, VkImageView sampled2d);
    static void computeBarrier(VkCommandBuffer commands);
};

} // namespace stok
