#pragma once

// Private: the inside of GpuDevice. Only engine/src/gpu/ and (later) engine/src/render/ include this.

#include "stok/gpu/gpu_device.hpp"

#include <volk.h> // first: it defines VK_NO_PROTOTYPES before vulkan_core.h is seen

#include <VkBootstrap.h>

#define VMA_STATIC_VULKAN_FUNCTIONS 0 // same settings as vma_impl.cpp
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 1
#pragma warning(push, 0) // third-party header: not built with our /W4 /WX
#include <vma/vk_mem_alloc.h>
#pragma warning(pop)

#include "stok/core/handle.hpp"

#include <SDL3/SDL_vulkan.h>

#include <functional>
#include <memory>
#include <mutex>
#include <vector>

namespace stok {

struct GpuBufferData {
    VkBuffer buffer = VK_NULL_HANDLE;
    VmaAllocation allocation = nullptr;
    GpuBufferDesc desc;
    uint64_t bytes = 0; // what VMA allocated
    void *mapped = nullptr;
    VkDeviceAddress address = 0;
};

struct GpuImageData {
    VkImage image = VK_NULL_HANDLE;
    VmaAllocation allocation = nullptr;
    GpuImageDesc desc;
    uint64_t bytes = 0;
};

// One of the frames in flight: its own command pool (reset when the slot comes round again), and the work to do once
// the GPU is done with every frame that could have used something retired while this slot was current.
struct GpuFrameSlot {
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer commands = VK_NULL_HANDLE;
    uint64_t submittedValue = 0; // timeline value this slot's last submit signals (0 = never used)
    std::vector<std::function<void()>> deletions;
    VkQueryPool queries = VK_NULL_HANDLE;  // 2 timestamps per pass (Task 2.12a); null when the GPU has no timestamps
    std::vector<std::string> passNames;     // the passes recorded into the slot's command buffer, in order
    bool timingsPending = false;            // passNames holds passes whose timestamps nobody has read yet
};

// The window's swapchain (gpu_swapchain.cpp). Main thread only, like the frame functions.
struct GpuSwapchain {
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    SDL_Window *window = nullptr;
    VkSwapchainKHR handle = VK_NULL_HANDLE; // null while the window has no area
    std::vector<VkImage> images;            // owned by the swapchain
    std::vector<VkImageView> views;
    std::vector<VkSemaphore> renderDone;    // one per image: signaled by the frame's submit, waited by the present
    VkSemaphore imageAvailable[GpuDevice::FRAMES_IN_FLIGHT] = {}; // one per frame slot
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkExtent2D extent{};
    GpuPresentMode requestedMode = GpuPresentMode::Fifo;
    GpuPresentMode mode = GpuPresentMode::Fifo; // in use
    GpuPresentMode builtForMode = GpuPresentMode::Fifo; // the requested mode the current swapchain was built for
    bool dirty = false;           // recreate at the next acquire
    bool acquiredThisFrame = false;
    uint32_t imageIndex = 0;      // valid while acquiredThisFrame
    GpuSwapchainInfo counters;    // the public view; size and mode are kept up to date
};

// What the pipeline builder takes (gpu_pipeline.cpp). Dynamic rendering only: no render pass objects. Viewport and scissor are
// dynamic state, everything else is fixed per pipeline.
struct GpuGraphicsPipelineDesc {
    std::string name; // debug name and log text
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkShaderModule vertex = VK_NULL_HANDLE;
    VkShaderModule fragment = VK_NULL_HANDLE;
    // Task 10.6: with a mesh module the pipeline has task (optional), mesh and fragment stages and no vertex stage or vertex input state
    VkShaderModule task = VK_NULL_HANDLE;
    VkShaderModule mesh = VK_NULL_HANDLE;
    const char *taskEntry = "tsMain";
    const char *meshEntry = "msMain";
    const char *vertexEntry = "vsMain";
    const char *fragmentEntry = "fsMain";
    std::vector<VkFormat> colorFormats; // the attachments of the vkCmdBeginRendering this pipeline is used in
    VkPrimitiveTopology topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkCullModeFlags cullMode = VK_CULL_MODE_BACK_BIT;
    VkFrontFace frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    bool blend = false; // standard alpha blending on every colour attachment
    bool premultiplied = false; // Task 11.6: with `blend`, the shader's rgb is already times alpha: src ONE, dst ONE_MINUS_SRC_ALPHA (alpha 0 = additive)
    bool wireframe = false; // Task 5.10: VK_POLYGON_MODE_LINE (needs the fillModeNonSolid feature)
    // The depth attachment of the vkCmdBeginRendering this pipeline is used in (UNDEFINED = none). Reversed-Z: the default test is
    // GREATER and the buffer is cleared to 0 (docs/CONVENTIONS.md).
    VkFormat depthFormat = VK_FORMAT_UNDEFINED;
    bool depthTest = false;
    bool depthWrite = false;
    VkCompareOp depthCompare = VK_COMPARE_OP_GREATER;
    // Static depth bias (Task 5.4a). The bias added to a fragment's depth is constant * r + slope * maxSlope (clamped to +-clamp when
    // clamp != 0), r being the smallest resolvable depth step of the primitive; a positive value moves depth towards 1.
    bool depthBias = false;
    float depthBiasConstant = 0.0f;
    float depthBiasClamp = 0.0f;
    float depthBiasSlope = 0.0f;
};

// A view of part of an image (Task 5.4a): a mip range and a layer range, as a 2D, 2D array, cube or cube array view. `format` other than
// the image's own needs GpuImageDesc::mutableFormat. aspect is picked from the format (depth for Depth32Float, colour otherwise).
enum class GpuViewKind { Image2D, Image2DArray, Cube, CubeArray };
struct GpuImageViewDesc {
    GpuViewKind kind = GpuViewKind::Image2D;
    uint32_t baseMip = 0;
    uint32_t mipCount = 1;
    uint32_t baseLayer = 0;
    uint32_t layerCount = 1; // 6 for a cube, a multiple of 6 for a cube array
    GpuFormat format = GpuFormat::Rgba8Unorm;
    bool useImageFormat = true; // true: the image's own format (the `format` field is ignored)
    std::string name;
};

struct GpuSamplerDesc {
    VkFilter filter = VK_FILTER_LINEAR;
    VkSamplerMipmapMode mipmap = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    VkSamplerAddressMode address = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    float maxAnisotropy = 1.0f; // 1 = off
    bool compare = false;       // a comparison sampler (shadow maps): sampleCmp returns compare(reference, stored depth)
    VkCompareOp compareOp = VK_COMPARE_OP_GREATER_OR_EQUAL;
    std::string name;
};

struct GpuDevice::Impl {
    vkb::Instance instance;
    vkb::Device device;
    VkQueue graphicsQueue = VK_NULL_HANDLE;
    uint32_t graphicsQueueFamily = 0;
    GpuDeviceInfo info;

    VmaAllocator allocator = nullptr;
    bool debugUtils = false; // VK_EXT_debug_utils is on, so objects can be named

    mutable std::mutex resourceMutex; // guards the pools and the counters below
    HandlePool<GpuBufferData, GpuBufferTag> buffers{MemoryTag::Render};
    HandlePool<GpuImageData, GpuImageTag> images{MemoryTag::Render};
    GpuDevice::MemoryStats live; // bytes/count per tag and live totals (the vma* fields are filled on demand)

    // Frames (gpu_frames.cpp). Begin/end are main-thread only; deletions are guarded by deletionMutex.
    GpuFrameSlot frames[GpuDevice::FRAMES_IN_FLIGHT];
    VkSemaphore timeline = VK_NULL_HANDLE;
    uint64_t framesBegun = 0;
    int64_t framesSubmitted = 0;
    bool frameOpen = false;
    mutable std::mutex deletionMutex;
    uint32_t currentSlot = 0; // where retire() queues its deletion
    int64_t pendingDeletions = 0;
    int64_t executedDeletions = 0;

    // GPU pass timing (gpu_frames.cpp). Main thread only.
    struct PassStat {
        std::string name;
        double lastMs = 0.0;
        double totalMs = 0.0;
        int64_t samples = 0;
    };
    bool timestampsSupported = false;
    double timestampPeriodNs = 1.0; // nanoseconds per tick
    uint64_t timestampMask = ~0ull; // the valid bits of a timestamp
    std::vector<PassStat> passStats;
    int openPass = -1; // index into the current slot's passNames while a pass is open
    void resolveSlot(GpuFrameSlot &slot);  // the slot's frame is finished: read its timestamps into passStats
    void resolveFinished();                // every slot whose frame is finished, without waiting

    ~Impl();

    bool createFrames(std::string &error);
    void destroyFrames();
    void runAllDeletions(); // device idle

    // Presentation, only when the device was created with a window (gpu_swapchain.cpp).
    std::unique_ptr<GpuSwapchain> swapchain;
    bool createSwapchainObjects(std::string &error); // semaphores for a new GpuSwapchain
    void destroySwapchain();                         // device idle: everything incl. surface
    bool rebuildSwapchain(bool *hasArea);            // device idle inside: (re)creates for the surface's current size

    // Pipelines (gpu_pipeline.cpp). One VkPipelineCache serves every pipeline; its bytes can be saved and loaded.
    VkPipelineCache pipelineCache = VK_NULL_HANDLE;
    GpuPipelineStats pipelineStats;
    mutable std::mutex pipelineMutex; // guards pipelineStats and the cache handle
    bool createPipelineCache(const void *data, size_t bytes, std::string &error);
    void destroyPipelineCache();
    // A SPIR-V binary, checked for size and magic number first. VK_NULL_HANDLE and a message on failure.
    VkShaderModule createShaderModule(const void *spirv, size_t bytes, const std::string &name, std::string &error);
    // VK_NULL_HANDLE and a message on failure. Destroy with vkDestroyPipeline once no frame in flight uses it.
    VkPipeline createGraphicsPipeline(const GpuGraphicsPipelineDesc &desc, std::string &error);

    // Compute and views (gpu_compute.cpp, Task 5.4a). VK_NULL_HANDLE and a message on failure; destroy views, samplers and pipelines with
    // defer() when a frame in flight may still use them.
    VkPipeline createComputePipeline(VkPipelineLayout layout, VkShaderModule module, const char *entry, const std::string &name, std::string &error);
    VkImageView createImageView(GpuImageHandle image, const GpuImageViewDesc &desc, std::string &error);
    VkSampler createSampler(const GpuSamplerDesc &desc, std::string &error);

    // Uploads (gpu_upload.cpp): a transient command pool and a fence for the one-shot copies, made on first use.
    VkCommandPool uploadPool = VK_NULL_HANDLE;
    VkFence uploadFence = VK_NULL_HANDLE;
    GpuUploadStats uploadStats;
    mutable std::mutex uploadMutex; // guards the three above
    void destroyUpload();
    // Records into a one-shot command buffer, submits it on the graphics queue and waits for the fence (gpu_upload.cpp).
    bool submitOneShot(const std::function<void(VkCommandBuffer)> &record, std::string &error);

    // Runs `function` once the GPU has finished the frames that could still use something the caller just stopped
    // using (a view of a retired image, say). Any thread.
    void defer(std::function<void()> function);

    void setObjectName(VkObjectType type, uint64_t handle, const std::string &name);
    // Frees every resource that is still alive and logs it as a leak. Called with the device idle, before the allocator dies.
    void releaseLeakedResources();
};

// How the renderer reaches Vulkan (decision 016). Only engine/src/gpu/ and engine/src/render/ may use this or include this
// header; tools/check_deps.py fails the build otherwise.
struct GpuInternalAccess {
    static GpuDevice::Impl &get(GpuDevice &device) { return *device.impl_; }
};
// The Vulkan format of a GpuFormat (VK_FORMAT_UNDEFINED for an invalid value).
VkFormat gpuFormatToVk(GpuFormat format);

inline GpuDevice::Impl &gpuInternal(GpuDevice &device) { return GpuInternalAccess::get(device); }

} // namespace stok
