#pragma once

// Task 10.4 (decision 084): the depth pyramid the occlusion culling tests against. Owns an R32F image with a full mip chain (level 0 = the size of
// the depth buffer, every level the minimum of 2x2 below it), the two compute pipelines of shaders/hiz.slang and one descriptor set per level. The
// renderer declares the image to the render graph (written as storage by the pass `hiz`, read as a sampled image by the second culling pass) and calls
// record() from the graph pass. Internal to engine/src/render/.

#include "gpu/gpu_device_impl.hpp"

#include <string>

namespace stok {

class Vfs;

class Hiz {
  public:
    static constexpr uint32_t MAX_LEVELS = 14;

    // `maxReduction` (Task 11.8b): every level keeps the maximum of 2x2 below it (the nearest surface) instead of the minimum, for the SSR ray march.
    bool create(GpuDevice &device, Vfs &vfs, std::string *error, bool maxReduction = false);
    void destroy(); // the GPU is idle
    bool created() const { return device_ != nullptr; }
    // (Re)builds the pyramid for a depth buffer of this size (waits for the GPU) and points level 0 at `depthView`.
    bool resize(uint32_t width, uint32_t height, VkImageView depthView, std::string *error);
    // The depth image is in the depth-read layout, the pyramid in VK_IMAGE_LAYOUT_GENERAL here and after.
    // `forFragment` (Task 11.8b): the lit shader reads the pyramid too, so the barriers also cover the fragment stage.
    void record(VkCommandBuffer commands, bool forFragment = false);

    VkImage image() const { return pyramidImage_; }
    VkImageView sampledView() const { return sampledView_; } // all levels, for the culling shader
    uint32_t width() const { return width_; }
    uint32_t height() const { return height_; }
    uint32_t levels() const { return levels_; }
    uint64_t bytes() const { return bytes_; }

  private:
    GpuDevice *device_ = nullptr;
    GpuImageHandle pyramid_;
    VkImage pyramidImage_ = VK_NULL_HANDLE;
    VkImageView levelViews_[MAX_LEVELS] = {};
    VkImageView sampledView_ = VK_NULL_HANDLE;
    VkShaderModule module_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkPipeline copyPipeline_ = VK_NULL_HANDLE;
    VkPipeline downPipeline_ = VK_NULL_HANDLE;
    VkDescriptorSet sets_[MAX_LEVELS] = {};
    uint32_t width_ = 0, height_ = 0, levels_ = 0;
    uint64_t bytes_ = 0;

    void destroySizeDependent();
    void writeImage(VkDescriptorSet set, uint32_t binding, VkDescriptorType type, VkImageView view, VkImageLayout layout);
};

} // namespace stok
