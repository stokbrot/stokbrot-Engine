#pragma once

#include "stok/core/export.hpp"
#include "stok/gpu/gpu_resources.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace stok {

class CVarRegistry;
class FrameStats;
class Window;

// The Vulkan instance, the chosen physical device and the logical device with its graphics queue.
// Vulkan stays private: no Vulkan type appears in this header (decision 013).
//
// Requirements: Vulkan 1.3 and every feature in gpuRequiredFeatures(). A device that lacks one is
// rejected with a message naming the device, the feature and the Vulkan version it belongs to.
// Only one GpuDevice may exist at a time (the Vulkan function pointers are process-wide).

struct GpuDeviceConfig {
    std::string appName = "Stokbrot";
    bool validation = true; // enable VK_LAYER_KHRONOS_validation if it is installed (a warning if not)
    // Task 5.4b: also enable the layer's synchronization validation (missing barriers show up as validation errors). Slower; the environment
    // variable STOK_SYNC_VALIDATION=1 turns it on for every device, which is how the test suite is run with it (cvar gpu.sync_validation).
    bool syncValidation = false;
    // With a window the device also creates a Vulkan surface and a swapchain for it (the window must have been created with
    // WindowConfig::vulkan), picks a GPU that can present to it, and the Renderer presents into it. nullptr = no presentation.
    // The window must outlive the device.
    Window *window = nullptr;
    std::vector<std::string> requiredExtensions; // device extensions on top of the engine's own
    std::string simulateMissingFeature; // tests: treat this required feature as unsupported (cvar gpu.simulate_missing_feature)
    // Task 11.9b: enable VK_KHR_acceleration_structure + VK_KHR_ray_query (only the lightmap baker asks). GpuDeviceInfo::rayQuery says if the
    // device took them; a GPU without them still gives a device. forceNoRayQuery pretends it lacks them (tests of the refusal).
    bool rayQuery = false;
    bool forceNoRayQuery = false;
    bool noMeshShaders = false;         // Task 10.6: do not enable VK_EXT_mesh_shader even when the GPU has it (tests of the fallback)
};

struct GpuDeviceInfo {
    std::string name;       // "NVIDIA GeForce RTX 3060 Ti"
    std::string type;       // discrete, integrated, virtual, cpu, other
    std::string apiVersion; // "1.4.341": what the device supports (the engine uses 1.3)
    std::string driver;     // "NVIDIA 610.88"
    bool validation = false; // the validation layer is really active
    bool syncValidation = false; // ... with synchronization validation
    bool rayQuery = false;       // Task 11.9b: acceleration structures and ray queries are enabled on the device
    bool meshShaders = false;    // Task 10.6: VK_EXT_mesh_shader (task and mesh stages) is enabled on the device
};

enum class GpuPresentMode { Fifo, FifoRelaxed, Mailbox, Immediate }; // vsync, vsync unless late, triple buffer, no sync
STOK_API const char *gpuPresentModeName(GpuPresentMode mode); // "fifo", "fifo_relaxed", "mailbox", "immediate"
STOK_API bool gpuPresentModeFromName(std::string_view name, GpuPresentMode *out);

struct GpuSwapchainInfo {
    bool exists = false; // false while the window has no area
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t imageCount = 0;
    GpuFormat format = GpuFormat::Bgra8Srgb;
    GpuPresentMode mode = GpuPresentMode::Fifo; // in use, which may differ from the requested one
    int64_t acquired = 0;    // images taken
    int64_t presented = 0;   // images shown
    int64_t recreations = 0; // swapchains built after the first
    int64_t outOfDate = 0;   // Vulkan said out of date (acquire or present)
    int64_t suboptimal = 0;  // Vulkan said suboptimal
    int64_t skipped = 0;     // acquire calls refused because the window had no area
};

// Graphics pipelines made so far (Task 2.6). A pipeline counts as a cache hit when the driver says it took the pipeline from the
// pipeline cache (VK_PIPELINE_CREATION_FEEDBACK_APPLICATION_PIPELINE_CACHE_HIT_BIT), which needs data loaded with loadPipelineCache.
struct GpuPipelineStats {
    int64_t created = 0;
    int64_t cacheHits = 0;
    int64_t shaderModules = 0;  // created so far
    double createSeconds = 0.0; // time spent in vkCreateGraphicsPipelines
    int64_t cacheBytes = 0;     // size of the cache right now
};

// How long the GPU spent in one named pass (Task 2.12a), from timestamp queries around beginPass/endPass.
struct GpuPassTime {
    std::string name;
    double lastMs = 0.0;    // the newest frame the GPU has finished
    double averageMs = 0.0; // over every finished frame so far
    int64_t samples = 0;    // frames measured
};

// Staging uploads so far (Task 2.7).
struct GpuUploadStats {
    int64_t uploads = 0;
    int64_t bytes = 0;
    double seconds = 0.0; // CPU time spent in uploadToBuffer, which includes waiting for the copy
};

struct GpuRequiredFeature {
    const char *name;    // as in the Vulkan feature struct: "dynamicRendering"
    const char *version; // the struct it lives in: "1.0", "1.1", "1.2", "1.3"
};

// What the debug messenger saw since the process started (all devices); feeds the stats file.
struct GpuValidationCounts {
    int64_t errors = 0;
    int64_t warnings = 0; // warnings and performance warnings
};

class STOK_API GpuDevice {
  public:
    // nullptr and a readable message in `error` when no usable GPU is found or Vulkan fails.
    static std::unique_ptr<GpuDevice> create(const GpuDeviceConfig &config, std::string *error);
    ~GpuDevice(); // waits for the GPU to be idle, then destroys device, messenger and instance

    GpuDevice(const GpuDevice &) = delete;
    GpuDevice &operator=(const GpuDevice &) = delete;

    const GpuDeviceInfo &info() const;

    // Tests: sends a message through the debug messenger, as a layer would. False if no messenger exists
    // (validation off). Lets a test prove that messages are counted without provoking real misuse.
    bool debugSubmitMessage(bool error, std::string_view text);

    // Buffers and images. Memory comes from VMA; the handle pools are guarded by a mutex, so any thread may
    // create and destroy. A failed create returns the null handle and fills `error`; an invalid description
    // (zero size or extent, no usage) is refused the same way, never passed to Vulkan.
    GpuBufferHandle createBuffer(const GpuBufferDesc &desc, std::string *error = nullptr);
    GpuImageHandle createImage(const GpuImageDesc &desc, std::string *error = nullptr);
    bool destroyBuffer(GpuBufferHandle handle); // false (harmless) for a null or stale handle
    bool destroyImage(GpuImageHandle handle);
    // Persistently mapped memory of an Upload or Readback buffer; nullptr for Device buffers and stale handles.
    void *mappedData(GpuBufferHandle handle) const;
    // Bytes VMA gave the resource (at least the requested size); 0 for stale handles.
    uint64_t bufferBytes(GpuBufferHandle handle) const;
    uint64_t imageBytes(GpuImageHandle handle) const;

    // Frames. FRAMES_IN_FLIGHT slots, each with its own command pool, share one timeline semaphore; the CPU runs at most
    // that many frames ahead of the GPU. Main thread only, strictly beginFrame, (record), endFrame, beginFrame, ...
    static constexpr uint32_t FRAMES_IN_FLIGHT = 2;
    // Waits until the GPU finished the frame that used this slot FRAMES_IN_FLIGHT frames ago, runs the deletions that
    // were queued for it, resets its command pool and opens its command buffer.
    void beginFrame();
    // Closes the command buffer and submits it; the semaphore value it signals tells beginFrame when it is done.
    void endFrame();
    // Debug label and GPU timing around a group of commands in the open frame (Task 2.12a). The label shows up in RenderDoc and
    // in validation messages (when validation is on); the time is the GPU time between the start and the end of the pass. Passes
    // do not nest, at most MAX_PASSES per frame (more are labelled but not timed), names are lowercase words ("scene", "blit").
    static constexpr uint32_t MAX_PASSES = 32; // Task 5.1: raised from 8 so every pass of Phase 5 is timed
    void beginPass(const char *name);
    void endPass();
    // The timings of every pass name seen so far, in the order they were first used. Only frames the GPU has finished count, so
    // right after startup it is empty. Empty too when the GPU cannot take timestamps (timestampsSupported()).
    std::vector<GpuPassTime> passTimes() const;
    bool timestampsSupported() const;
    uint32_t frameSlot() const;     // slot of the frame begun last (0 .. FRAMES_IN_FLIGHT-1)
    int64_t framesSubmitted() const; // endFrame calls so far
    void waitIdle();                // blocks until the GPU has finished everything (shutdown, tests)

    // Like destroyBuffer/destroyImage for a resource the GPU may still be using: the handle goes stale now (and leaves
    // the memory stats), the Vulkan object is destroyed once the frames that could have used it are finished.
    bool retireBuffer(GpuBufferHandle handle);
    bool retireImage(GpuImageHandle handle);
    int64_t pendingDeletions() const; // retired, not yet destroyed
    int64_t executedDeletions() const;

    // Upload path (Task 2.7). Copies `size` bytes to `dstOffset` of a buffer through a temporary staging buffer and a one-shot
    // transfer submit, and returns when the copy is finished and visible to every later GPU read (vertex, index, storage).
    // The destination needs the TransferDst usage. Main thread only (it submits to the same queue as the frames). False and a
    // message for a stale handle, a missing usage or a range outside the buffer; nothing is copied then.
    bool uploadToBuffer(GpuBufferHandle dst, uint64_t dstOffset, const void *data, uint64_t size, std::string *error = nullptr);
    // Texture upload (Task 2.9). `pixels` are the tightly packed texels of mip 0 (size must be width * height * bytes per pixel). With
    // `generateMips` the rest of the chain is built on the GPU by linear blits (filtering happens in linear light for sRGB formats);
    // without it the image must have a single mip level. The image needs the Sampled, TransferDst and (for mips) TransferSrc usages.
    // Afterwards every mip is readable by shaders (shader-read layout) and the copy is visible to every later use. Synchronous and
    // main-thread only like uploadToBuffer; a stale handle, a missing usage or a size mismatch is refused before Vulkan is called.
    bool uploadToImage(GpuImageHandle dst, const void *pixels, uint64_t size, bool generateMips, std::string *error = nullptr);
    // Upload of a complete, precomputed mip chain (Task 3.4a; the only way to fill a block-compressed image). `data` holds all
    // `mipLevels` levels of the image one after the other, level 0 first, each tightly packed in whole blocks (gpuImageChainBytes gives the
    // size); every level is copied as it is, nothing is filtered. Needs the TransferDst usage. Afterwards every mip is readable by shaders.
    // Refused before Vulkan is called: a stale handle, a missing usage, a size that is not gpuImageChainBytes(...) of the image.
    bool uploadMipChain(GpuImageHandle dst, const void *data, uint64_t size, std::string *error = nullptr);
    // Number of mip levels of a full chain down to 1x1: floor(log2(max(width, height))) + 1; 0 for a zero size.
    static uint32_t mipLevelCount(uint32_t width, uint32_t height);
    GpuUploadStats uploadStats() const;
    // GPU address of a buffer created with GpuBufferUsage::DeviceAddress, for vertex pulling; 0 for any other buffer or a stale handle.
    uint64_t bufferAddress(GpuBufferHandle handle) const;

    // Tests: records a fill of the whole buffer (needs the TransferDst usage) into the open frame's command buffer, so the
    // buffer is "in use" once endFrame has submitted it. False without an open frame or for a stale handle.
    bool debugFillBuffer(GpuBufferHandle handle, uint32_t value);

    // Presentation (Task 2.5; only with GpuDeviceConfig::window). The swapchain follows the window: it is recreated when the
    // window's pixel size changes, when Vulkan says it is out of date, and when the present mode changes; while the window has
    // no area (minimized) nothing is acquired or presented and the frames still run.
    bool hasSwapchain() const;
    // Request a present mode; the one used is the nearest the GPU supports (fifo always exists), applied at the next acquire.
    void setPresentMode(GpuPresentMode mode);
    // Between beginFrame and endFrame: takes the next swapchain image (recreating the swapchain first if needed). False when
    // there is nothing to draw to this frame (minimized window); then endFrame presents nothing. At most once per frame.
    bool acquireSwapchainImage();
    GpuSwapchainInfo swapchainInfo() const; // size, format, mode in use and counters; all zero without a swapchain

    // Pipeline cache (Task 2.6). Load before creating pipelines; data from another driver or GPU is detected by the driver and
    // ignored (the cache then starts empty), so that is not an error. pipelineCacheData() is what to save at shutdown.
    bool loadPipelineCache(const void *data, size_t bytes, std::string *error = nullptr);
    std::vector<uint8_t> pipelineCacheData() const;
    GpuPipelineStats pipelineStats() const;

    struct MemoryStats {
        int64_t bytes[GPU_MEMORY_TAG_COUNT] = {}; // live resource bytes per GpuMemoryTag
        int64_t count[GPU_MEMORY_TAG_COUNT] = {}; // live resources per GpuMemoryTag
        int64_t liveBuffers = 0;
        int64_t liveImages = 0;
        int64_t vmaBlockBytes = 0;      // VkDeviceMemory VMA holds from the driver
        int64_t vmaAllocationBytes = 0; // part of that in use by resources
        int64_t vmaAllocations = 0;
    };
    MemoryStats memoryStats() const;
    // Sets counters gpu.memory.<tag>.bytes / .count, gpu.memory.total.bytes, gpu.memory.vma.blockBytes, gpu.buffers, gpu.images,
    // gpu.frames, gpu.deletions.pending, gpu.deletions.executed,
    // gpu.pipelines, gpu.pipelines.cacheHits, gpu.pipelines.createMs, gpu.shaderModules, gpu.pipelineCache.bytes,
    // gpu.uploads, gpu.upload.bytes, gpu.upload.ms.
    void reportStats(FrameStats &stats) const;

    struct Impl;

  private:
    friend struct GpuInternalAccess; // defined in the private gpu/gpu_device_impl.hpp: the renderer's way to Vulkan (decision 016)
    explicit GpuDevice(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

// Resources that were still alive when a GpuDevice was destroyed, since the process started (all devices).
// The destructor logs each one (name, tag, size) at error level, frees it, and counts it here; the player writes
// it as counter gpu.leaks and the smoke test requires 0.
STOK_API int64_t gpuLeakedResources();

STOK_API const std::vector<GpuRequiredFeature> &gpuRequiredFeatures();
STOK_API GpuValidationCounts gpuValidationCounts();

// gpu.validation (bool, read at startup; default on in debug and dev builds, off in release),
// gpu.simulate_missing_feature (string, tests only) and gpu.present_mode (string, see gpuPresentModeName). Safe to call twice.
STOK_API void registerGpuCVars(CVarRegistry &registry);

} // namespace stok
