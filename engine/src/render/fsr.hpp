#pragma once

// Task 11.3 (decision 094): FidelityFX Super Resolution 1 (MIT, see shaders/fsr.slang). EASU upscales the HDR scene target (internal size) to an
// RGBA16F picture of the output size when the scene renders smaller and TAA is off; the render_scale debug view draws a checkerboard of the internal
// pixels into the same picture. RCAS sharpens the tonemapped 8-bit picture. Owns the shader module, the three pipelines, the sets and the two
// images (created on demand: the upscaled picture and the LDR picture the tonemap draws when RCAS runs). Internal to engine/src/render/.

#include "gpu/gpu_device_impl.hpp"

#include <string>

namespace stok {

class Vfs;

class Fsr {
  public:
    struct Push { // shaders/fsr.slang FsrPush
        float con0[4];
        float con1[4];
        float con2[4];
        float con3[4];
        float params[4];   // x: RCAS attenuation
        uint32_t sizes[4]; // output size, input size
    };

    bool create(GpuDevice &device, Vfs &vfs, std::string *error);
    void destroy(); // the GPU is idle
    bool created() const { return device_ != nullptr; }
    // Frees the two images (waits for the GPU). The renderer calls it when the scene target changes; the next frame creates them again.
    void releaseImages();
    // Creates the upscaled picture (output size) and points the EASU set at `sourceView` (the scene target) if it does not exist yet.
    bool ensureUpscaled(uint32_t width, uint32_t height, VkImageView sourceView, std::string *error);
    // Creates the LDR picture (output size, sRGB with a UNORM view for RCAS) if it does not exist yet.
    bool ensureLdr(uint32_t width, uint32_t height, std::string *error);

    // The EASU constants for these sizes (input = the scene target, output = the upscaled picture) and the RCAS attenuation 2^-stops
    static Push makePush(uint32_t outputWidth, uint32_t outputHeight, uint32_t inputWidth, uint32_t inputHeight, float rcasStops);

    // Compute passes: scene target (sampled) -> upscaled picture (GENERAL)
    void recordEasu(VkCommandBuffer commands, const Push &push);
    void recordChecker(VkCommandBuffer commands, const Push &push);
    // Full-screen draw into `targetView` (a UNORM view of the output); the LDR picture is in the shader-read layout
    void recordRcas(VkCommandBuffer commands, VkImageView targetView, const Push &push);

    VkImage upscaledImage() const { return upscaledVk_; }
    VkImageView upscaledView() const { return upscaledView_; }
    VkImage ldrImage() const { return ldrVk_; }
    VkImageView ldrSrgbView() const { return ldrSrgbView_; }
    bool hasUpscaled() const { return !upscaled_.isNull(); }
    bool hasLdr() const { return !ldr_.isNull(); }
    uint64_t bytes() const { return bytes_; }

  private:
    GpuDevice *device_ = nullptr;
    VkShaderModule module_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkDescriptorSet easuSet_ = VK_NULL_HANDLE;
    VkDescriptorSet rcasSet_ = VK_NULL_HANDLE;
    VkPipeline easuPipeline_ = VK_NULL_HANDLE;
    VkPipeline checkerPipeline_ = VK_NULL_HANDLE;
    VkPipeline rcasPipeline_ = VK_NULL_HANDLE;
    GpuImageHandle upscaled_, ldr_;
    VkImage upscaledVk_ = VK_NULL_HANDLE;
    VkImage ldrVk_ = VK_NULL_HANDLE;
    VkImageView upscaledView_ = VK_NULL_HANDLE;
    VkImageView ldrSrgbView_ = VK_NULL_HANDLE;
    VkImageView ldrUnormView_ = VK_NULL_HANDLE;
    uint32_t upscaledWidth_ = 0, upscaledHeight_ = 0, ldrWidth_ = 0, ldrHeight_ = 0;
    uint64_t upscaledBytes_ = 0, ldrBytes_ = 0, bytes_ = 0;

    void releaseUpscaled();
    void releaseLdr();
};

} // namespace stok
