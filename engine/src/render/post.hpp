#pragma once

// Task 5.8 (decision 037): the post chain that replaces the blit from the scene target to the 8-bit target. Owns the bloom image (half size, a mip
// chain), the exposure histogram and the adapted exposure (a 1 x 1 image), the compute pipelines, the tonemap pipeline and every descriptor set.
// The renderer decides whether the chain runs (RenderView::post.enabled on a lit frame), declares the images to the render graph and calls
// recordCompute / recordTonemap from the graph passes `post` and `tonemap`. Internal to engine/src/render/.

#include "gpu/gpu_device_impl.hpp"
#include "stok/render/renderer.hpp"

#include <memory>
#include <string>
#include <vector>

namespace stok {

class Vfs;

class Post {
  public:
    static constexpr uint32_t MAX_BLOOM_LEVELS = 5;
    static constexpr uint32_t HISTOGRAM_BINS = 256;
    // Task 11.2: the chain can read one of several pictures of the output size: input 0 is the scene target (set by resize), inputs 1 and 2 the
    // TAA histories and input 3 the FSR upscaled picture (Task 11.3), all set with setInput. Each input has its own descriptor sets, so switching between frames in flight is safe.
    static constexpr uint32_t MAX_INPUTS = 4;

    // What one frame of the chain does (settings already resolved by the renderer)
    struct Params {
        float exposure = 1.0f;       // linear multiplier (2^EV)
        float bloomStrength = 0.0f;  // 0 = no bloom pass
        float deltaSeconds = 0.0f;   // 0: the adapted exposure jumps to its target
        float adaptationSpeed = 2.0f;
        uint32_t tonemap = 0;
        bool bloom = false;
        bool autoExposure = false;
        ColorGrading grading; // Task 13.2a
    };

    bool create(GpuDevice &device, Vfs &vfs, std::string *error);
    void destroy(); // the GPU is idle
    bool created() const { return device_ != nullptr; }
    // (Re)builds the size-dependent images and rewrites the descriptor sets for a scene target of this size (input 0). Waits for the GPU.
    bool resize(uint32_t width, uint32_t height, VkImageView hdrView, std::string *error);
    // Task 11.2: points input `index` (1 .. MAX_INPUTS - 1) at another picture of the same size. Only while no frame in flight uses the sets
    // (right after resize).
    void setInput(uint32_t index, VkImageView view);
    VkImageView exposureView() const { return exposureView_; }
    // Task 13.2a: the LUT of the grading (null = the identity LUT). Waits for the GPU when the LUT changes.
    bool setLut(const std::shared_ptr<const GradingLut> &lut, std::string *error);
    uint64_t lutUploads() const { return lutUploads_; }

    // The compute half (histogram, exposure, bloom chain). Every image the graph declared for it is in VK_IMAGE_LAYOUT_GENERAL here and after.
    void recordCompute(VkCommandBuffer commands, const Params &params, uint32_t input = 0);
    // The full-screen draw into the sRGB target view; hdr, bloom and exposure are in the shader-read layout.
    void recordTonemap(VkCommandBuffer commands, VkImageView targetView, const Params &params, uint32_t input = 0);

    // Reads an image back (waits for the GPU): the bloom level `mip` (rgba) or the exposure (r in the first float of each texel). The images are in
    // the shader-read layout after a frame that ran the chain.
    bool readImage(PostImage which, uint32_t mip, std::vector<float> *rgba, uint32_t *width, uint32_t *height, std::string *error);

    uint32_t bloomLevels() const { return levels_; }
    bool exposureWritten() const { return exposureWritten_; }
    uint64_t bytes() const { return bytes_; }
    // The images as the render graph sees them
    VkImage bloomImage() const { return bloomImage_; }
    VkImage histogramImage() const { return histogramImage_; }
    VkImage exposureImage() const { return exposureImage_; }

  private:
    GpuDevice *device_ = nullptr;
    GpuImageHandle bloom_, histogram_, exposure_;
    VkImage bloomImage_ = VK_NULL_HANDLE;
    VkImage histogramImage_ = VK_NULL_HANDLE;
    VkImage exposureImage_ = VK_NULL_HANDLE;
    VkImageView bloomViews_[MAX_BLOOM_LEVELS] = {};
    VkImageView histogramView_ = VK_NULL_HANDLE;
    VkImageView exposureView_ = VK_NULL_HANDLE;
    GpuImageHandle lut_;
    VkImageView lutView_ = VK_NULL_HANDLE;
    std::shared_ptr<const GradingLut> lutData_;
    uint64_t lutUploads_ = 0;
    VkSampler sampler_ = VK_NULL_HANDLE;
    VkShaderModule module_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkPipeline histogramPipeline_ = VK_NULL_HANDLE;
    VkPipeline exposurePipeline_ = VK_NULL_HANDLE;
    VkPipeline downPipeline_ = VK_NULL_HANDLE;
    VkPipeline upPipeline_ = VK_NULL_HANDLE;
    VkPipeline tonemapPipeline_ = VK_NULL_HANDLE;
    VkDescriptorSet histogramSets_[MAX_INPUTS] = {};
    VkDescriptorSet exposureSet_ = VK_NULL_HANDLE;
    VkDescriptorSet downSets_[MAX_BLOOM_LEVELS] = {};
    VkDescriptorSet upSets_[MAX_BLOOM_LEVELS] = {};
    VkDescriptorSet tonemapSets_[MAX_INPUTS] = {};
    VkDescriptorSet inputDownSets_[MAX_INPUTS] = {}; // level 0 of the bloom chain, which reads the input (downSets_[0] is unused)
    uint32_t width_ = 0, height_ = 0;           // the scene target
    uint32_t bloomWidth_ = 0, bloomHeight_ = 0; // level 0 of the bloom chain
    uint32_t levels_ = 0;
    bool histogramCleared_ = false; // the histogram image holds zeros
    bool exposureWritten_ = false;  // the exposure image holds an adapted value (otherwise the next run starts from 1)
    uint64_t bytes_ = 0;

    void destroySizeDependent();
    void writeImage(VkDescriptorSet set, uint32_t binding, VkDescriptorType type, VkImageView view, VkImageLayout layout);
    void writeSampler(VkDescriptorSet set);
    static void computeBarrier(VkCommandBuffer commands);
};

} // namespace stok
