#pragma once

// Task 11.8b (decision 102): screen-space reflections. The ray march itself runs in the lit shader (shaders/pbr.slang, which knows its fragment's normal
// and roughness); this class owns what the march reads: a depth pyramid with the MAXIMUM of 2x2 per level (the nearest surface under reversed-Z; the
// culling pyramid is the minimum), and the colour history, a copy of the previous frame's scene target (after the opaque draws and the particles, before
// TAA) with a few mip levels that rough reflections sample. Both live in VK_IMAGE_LAYOUT_GENERAL for ever. Created the first time the cvar is on
// (a renderer that never uses SSR owns none of it). Internal to engine/src/render/.

#include "gpu/gpu_device_impl.hpp"
#include "render/hiz.hpp"

#include <string>

namespace stok {

class Vfs;

class Ssr {
  public:
    static constexpr uint32_t MAX_HISTORY_LEVELS = 6;

    bool create(GpuDevice &device, Vfs &vfs, std::string *error);
    void destroy(); // the GPU is idle
    bool created() const { return device_ != nullptr; }
    // (Re)creates the images for a scene target of this size (waits for the GPU): the pyramid follows `depthView`, the history copies `hdrView`.
    bool resize(uint32_t width, uint32_t height, VkImageView depthView, VkImageView hdrView, std::string *error);
    // True after a resize: the next recordHiz() puts both images into GENERAL, even in a frame that does not trace.
    bool needsInit() const { return needsInit_; }
    // Builds the pyramid (when `build`) and, after a resize, moves both images to GENERAL. The depth is in the depth-read layout.
    void recordHiz(VkCommandBuffer commands, bool build);
    // Copies the scene target (in the shader-read layout), multiplied by `scale` (1 / the frame's exposure), into the history and builds its mips.
    void recordHistory(VkCommandBuffer commands, float scale);

    VkImageView pyramidView() const { return hiz_.sampledView(); }
    VkImageView historyView() const { return historySampled_; }
    uint32_t width() const { return width_; }
    uint32_t height() const { return height_; }
    uint32_t pyramidLevels() const { return hiz_.levels(); }
    uint32_t historyLevels() const { return historyLevels_; }
    uint64_t bytes() const { return hiz_.bytes() + historyBytes_; }

  private:
    GpuDevice *device_ = nullptr;
    Hiz hiz_;
    GpuImageHandle history_;
    VkImage historyImage_ = VK_NULL_HANDLE;
    VkImageView levelViews_[MAX_HISTORY_LEVELS] = {};
    VkImageView historySampled_ = VK_NULL_HANDLE;
    VkShaderModule module_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkDescriptorSet sets_[MAX_HISTORY_LEVELS] = {};
    VkPipeline copyPipeline_ = VK_NULL_HANDLE;
    VkPipeline downPipeline_ = VK_NULL_HANDLE;
    uint32_t width_ = 0, height_ = 0, historyLevels_ = 0;
    uint64_t historyBytes_ = 0;
    bool needsInit_ = false;

    void destroySizeDependent();
    void writeImage(VkDescriptorSet set, uint32_t binding, VkDescriptorType type, VkImageView view, VkImageLayout layout);
};

} // namespace stok
