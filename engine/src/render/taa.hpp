#pragma once

// Task 11.2 (decision 093): temporal anti-aliasing. Owns two RGBA16F history images at the output size (ping-pong: a frame reads one and writes the
// other, and the one it wrote is what the post chain reads), the compute pipeline of shaders/taa.slang and one descriptor set per parity. The
// renderer declares the images to the render graph (pass `taa`) and decides when the history is reset. Internal to engine/src/render/.

#include "gpu/gpu_device_impl.hpp"

#include <string>

namespace stok {

class Vfs;

class Taa {
  public:
    struct Push { // shaders/taa.slang
        float outputSize[2];
        float inputSize[2];
        float jitter[2];
        float currentWeight = 0.1f;
        float exposure = 1.0f;
        uint32_t autoExposure = 0;
        uint32_t reset = 1;
        uint32_t pad[2] = {};
    };

    bool create(GpuDevice &device, Vfs &vfs, std::string *error);
    void destroy(); // the GPU is idle
    bool created() const { return device_ != nullptr; }
    // (Re)creates the histories at the output size and points the sets at the inputs (scene target, velocity, depth: the input size) and the
    // post chain's adapted exposure. Waits for the GPU. The next frame starts without history.
    bool resize(uint32_t outputWidth, uint32_t outputHeight, uint32_t inputWidth, uint32_t inputHeight, VkImageView currentView,
                VkImageView velocityView, VkImageView depthView, VkImageView exposureView, VkImageView pictureView, std::string *error);
    // Writes history[parity] from history[1 - parity]; every image is in the layout the graph gave it (sampled reads, GENERAL for the output).
    void record(VkCommandBuffer commands, uint32_t parity, const Push &push);
    // The debug view taa_rejection: history[parity] (GENERAL) -> the scene target (GENERAL), with the push of the last record.
    void recordShow(VkCommandBuffer commands, uint32_t parity);

    VkImage history(uint32_t parity) const { return images_[parity]; }
    VkImageView historyView(uint32_t parity) const { return views_[parity]; }
    uint32_t outputWidth() const { return outputWidth_; }
    uint32_t outputHeight() const { return outputHeight_; }
    uint32_t inputWidth() const { return inputWidth_; }
    uint32_t inputHeight() const { return inputHeight_; }
    uint64_t bytes() const { return bytes_; }

  private:
    GpuDevice *device_ = nullptr;
    GpuImageHandle histories_[2];
    VkImage images_[2] = {};
    VkImageView views_[2] = {};
    VkSampler sampler_ = VK_NULL_HANDLE;
    VkShaderModule module_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkDescriptorSet sets_[2] = {};
    VkPipeline pipeline_ = VK_NULL_HANDLE;
    VkPipeline showPipeline_ = VK_NULL_HANDLE;
    Push lastPush_{};
    uint32_t outputWidth_ = 0, outputHeight_ = 0, inputWidth_ = 0, inputHeight_ = 0;
    uint64_t bytes_ = 0;

    void destroySizeDependent();
};

} // namespace stok
