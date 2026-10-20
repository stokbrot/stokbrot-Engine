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

#include <functional>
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

    ~Impl();

    bool createFrames(std::string &error);
    void destroyFrames();
    void runAllDeletions(); // device idle

    void setObjectName(VkObjectType type, uint64_t handle, const std::string &name);
    // Frees every resource that is still alive and logs it as a leak. Called with the device idle, before the allocator dies.
    void releaseLeakedResources();
};

} // namespace stok
