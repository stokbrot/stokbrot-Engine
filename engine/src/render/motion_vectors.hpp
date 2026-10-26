#pragma once

// Task 11.1 (decision 092): the motion vectors. Owns the RG16F velocity image (the size of the scene target; UV units, uv_previous = uv - velocity)
// and the two compute pipelines of shaders/velocity_camera.slang: csCamera writes the motion of the whole picture from the depth buffer and the camera
// matrices (graph pass `velocity`), csShow turns it into the debug view `velocity` in the scene target (pass `velocity_view`). The draws that move
// are drawn over it by the renderer's own graphics pass `velocity_objects` (shaders/velocity.slang). The renderer declares the image to the render
// graph; the barriers are the graph's. Internal to engine/src/render/.

#include "gpu/gpu_device_impl.hpp"

#include <string>

namespace stok {

class Vfs;

class MotionVectors {
  public:
    static constexpr VkFormat FORMAT = VK_FORMAT_R16G16_SFLOAT;

    struct Push { // shaders/velocity_camera.slang
        float reproject[16]; // column-major: this frame's jittered clip -> the previous frame's clip
        float jitter[4];     // xy: this frame's jitter in NDC
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t pad[2] = {};
    };

    bool create(GpuDevice &device, Vfs &vfs, std::string *error);
    void destroy(); // the GPU is idle
    bool created() const { return device_ != nullptr; }
    // (Re)creates the velocity image for a target of this size (waits for the GPU) and points the shader at the depth and the scene target.
    bool resize(uint32_t width, uint32_t height, VkImageView depthView, VkImageView pictureView, std::string *error);
    // The depth image is in the depth-read layout, the velocity image in GENERAL.
    void recordCamera(VkCommandBuffer commands, const Push &push);
    // The velocity image and the scene target are in GENERAL.
    void recordShow(VkCommandBuffer commands);

    VkImage image() const { return image_; }
    VkImageView view() const { return view_; }
    uint64_t bytes() const { return bytes_; }

  private:
    GpuDevice *device_ = nullptr;
    GpuImageHandle velocity_;
    VkImage image_ = VK_NULL_HANDLE;
    VkImageView view_ = VK_NULL_HANDLE;
    VkShaderModule module_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkDescriptorSet set_ = VK_NULL_HANDLE;
    VkPipeline cameraPipeline_ = VK_NULL_HANDLE;
    VkPipeline showPipeline_ = VK_NULL_HANDLE;
    uint32_t width_ = 0, height_ = 0;
    uint64_t bytes_ = 0;
    Push lastPush_{};

    void destroySizeDependent();
};

} // namespace stok
