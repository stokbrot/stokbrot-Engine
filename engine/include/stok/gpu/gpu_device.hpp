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

// The Vulkan instance, the chosen physical device and the logical device with its graphics queue.
// Vulkan stays private: no Vulkan type appears in this header (decision 013).
//
// Requirements: Vulkan 1.3 and every feature in gpuRequiredFeatures(). A device that lacks one is
// rejected with a message naming the device, the feature and the Vulkan version it belongs to.
// Only one GpuDevice may exist at a time (the Vulkan function pointers are process-wide).

struct GpuDeviceConfig {
    std::string appName = "Stokbrot";
    bool validation = true; // enable VK_LAYER_KHRONOS_validation if it is installed (a warning if not)
    // Always headless for now (no surface or swapchain extensions); presentation is Task 2.5.
    std::vector<std::string> requiredExtensions; // device extensions on top of the engine's own
    std::string simulateMissingFeature; // tests: treat this required feature as unsupported (cvar gpu.simulate_missing_feature)
};

struct GpuDeviceInfo {
    std::string name;       // "NVIDIA GeForce RTX 3060 Ti"
    std::string type;       // discrete, integrated, virtual, cpu, other
    std::string apiVersion; // "1.4.341": what the device supports (the engine uses 1.3)
    std::string driver;     // "NVIDIA 610.88"
    bool validation = false; // the validation layer is really active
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
    // Sets counters gpu.memory.<tag>.bytes / .count, gpu.memory.total.bytes, gpu.memory.vma.blockBytes, gpu.buffers, gpu.images.
    void reportStats(FrameStats &stats) const;

    struct Impl;

  private:
    explicit GpuDevice(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

// Resources that were still alive when a GpuDevice was destroyed, since the process started (all devices).
// The destructor logs each one (name, tag, size) at error level, frees it, and counts it here; the player writes
// it as counter gpu.leaks and the smoke test requires 0.
STOK_API int64_t gpuLeakedResources();

STOK_API const std::vector<GpuRequiredFeature> &gpuRequiredFeatures();
STOK_API GpuValidationCounts gpuValidationCounts();

// gpu.validation (bool, read at startup; default on in debug and dev builds, off in release) and
// gpu.simulate_missing_feature (string, tests only). Safe to call twice.
STOK_API void registerGpuCVars(CVarRegistry &registry);

} // namespace stok
