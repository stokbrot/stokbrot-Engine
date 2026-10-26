#pragma once

// Task 11.7 (decision 098): ground-truth ambient occlusion. Owns a half resolution raw and denoised occlusion image, the full resolution result the lit
// shader reads (R16F, 1 = open), the three compute pipelines of shaders/gtao.slang (GTAO, bilateral denoise, depth aware upsample) and one descriptor set.
// The renderer declares the result to the render graph (written as storage by the pass `gtao`, sampled by the scene pass) and calls record() from
// the graph pass. Internal to engine/src/render/.

#include "gpu/gpu_device_impl.hpp"

#include <string>

namespace stok {

class Vfs;

class Gtao {
  public:
    struct Push { // shaders/gtao.slang
        float invViewProj[16];  // the jittered view-projection's inverse (the matrix the depth was drawn with), column-major
        float cameraRadius[4];  // xyz: camera position, w: radius in metres
        float focal;            // full resolution pixels per unit of tan(angle)
        float power;
        float noise;
        float falloffMul;
        float falloffAdd;
        float alpha;            // linear depth = beta / (depth - alpha)
        float beta;
        float pad0 = 0.0f;
        uint32_t fullWidth, fullHeight, halfWidth, halfHeight;
    };
    static_assert(sizeof(Push) == 128);

    bool create(GpuDevice &device, Vfs &vfs, std::string *error);
    void destroy(); // the GPU is idle
    bool created() const { return device_ != nullptr; }
    // (Re)creates the images for a depth buffer of this size (waits for the GPU) and points the set at `depthView`.
    bool resize(uint32_t width, uint32_t height, VkImageView depthView, std::string *error);
    // The depth image is in the depth-read layout and the result in GENERAL (the graph put them there); the two half resolution images are internal.
    void record(VkCommandBuffer commands, const Push &push);

    VkImage resultImage() const { return resultImage_; }
    VkImageView resultView() const { return resultView_; }
    uint32_t width() const { return width_; }
    uint32_t height() const { return height_; }
    uint64_t bytes() const { return bytes_; }

  private:
    GpuDevice *device_ = nullptr;
    GpuImageHandle raw_, blurred_, result_;
    VkImage rawImage_ = VK_NULL_HANDLE, blurredImage_ = VK_NULL_HANDLE, resultImage_ = VK_NULL_HANDLE;
    VkImageView rawView_ = VK_NULL_HANDLE, blurredView_ = VK_NULL_HANDLE, resultView_ = VK_NULL_HANDLE;
    VkShaderModule module_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkDescriptorSet set_ = VK_NULL_HANDLE;
    VkPipeline gtaoPipeline_ = VK_NULL_HANDLE;
    VkPipeline denoisePipeline_ = VK_NULL_HANDLE;
    VkPipeline upsamplePipeline_ = VK_NULL_HANDLE;
    uint32_t width_ = 0, height_ = 0, halfWidth_ = 0, halfHeight_ = 0;
    uint64_t bytes_ = 0;

    void destroySizeDependent();
    bool makeImage(GpuImageHandle *handle, VkImage *image, VkImageView *view, uint32_t width, uint32_t height, bool sampled, const char *name, std::string *error);
};

} // namespace stok
