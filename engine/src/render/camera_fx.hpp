#pragma once

// Task 13.2b (decision 129): depth of field and motion blur on the HDR scene target, before TAA. Owns the private images (half resolution colour,
// far and near fields, a copy of the scene target, the tile maximum of the velocity), the compute pipelines of shaders/camera_fx.slang and one
// descriptor set. The scene target, the depth buffer and the velocity image are the renderer's (the graph puts them in the right layouts); the private
// images are completely rewritten every frame, so they come out of UNDEFINED into GENERAL at the start of each record. Internal to engine/src/render/.

#include "gpu/gpu_device_impl.hpp"

#include <string>

namespace stok {

class Vfs;

class CameraFx {
  public:
    struct Push { // shaders/camera_fx.slang
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t halfWidth = 0;
        uint32_t halfHeight = 0;
        float focusDistance = 10.0f;
        float focalLength = 0.05f;
        float aperture = 2.8f;
        float sensorHeight = 0.024f;
        float nearPlane = 0.1f;
        float farPlane = 100.0f;
        float maxCoc = 12.0f;
        float viewModelDepth = 2.0f;
        float shutter = 0.5f;
        float maxBlur = 32.0f;
        uint32_t samples = 16;
        uint32_t tilesWidth = 0;
        uint32_t tilesHeight = 0;
        uint32_t pad[3] = {};
    };

    bool create(GpuDevice &device, Vfs &vfs, std::string *error);
    void destroy(); // the GPU is idle
    bool created() const { return device_ != nullptr; }
    bool sized() const { return width_ != 0; }
    uint32_t width() const { return width_; }
    uint32_t height() const { return height_; }
    // (Re)creates the private images for a scene target of this size (waits for the GPU) and points the shaders at the inputs.
    bool resize(uint32_t width, uint32_t height, VkImageView depthView, VkImageView velocityView, VkImageView hdrView, std::string *error);
    // The depth image is in the depth-read layout, the velocity image in a sampled layout, the scene target in GENERAL.
    void recordDof(VkCommandBuffer commands, const Push &push);
    void recordMotionBlur(VkCommandBuffer commands, const Push &push);

    uint64_t bytes() const { return bytes_; }

  private:
    GpuDevice *device_ = nullptr;
    static constexpr uint32_t IMAGES = 5;
    GpuImageHandle handles_[IMAGES]; // scratch, near, far, half colour, tiles
    VkImage images_[IMAGES] = {};
    VkImageView views_[IMAGES] = {};
    VkShaderModule module_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkDescriptorSet set_ = VK_NULL_HANDLE;
    VkPipeline downPipeline_ = VK_NULL_HANDLE;
    VkPipeline gatherPipeline_ = VK_NULL_HANDLE;
    VkPipeline compositePipeline_ = VK_NULL_HANDLE;
    VkPipeline tilePipeline_ = VK_NULL_HANDLE;
    VkPipeline copyPipeline_ = VK_NULL_HANDLE;
    VkPipeline blurPipeline_ = VK_NULL_HANDLE;
    uint32_t width_ = 0, height_ = 0;
    uint64_t bytes_ = 0;

    void destroySizeDependent();
    void begin(VkCommandBuffer commands, const Push &push, const uint32_t *images, uint32_t imageCount);
};

} // namespace stok
