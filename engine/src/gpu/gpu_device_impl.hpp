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

#include <mutex>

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

    ~Impl();

    void setObjectName(VkObjectType type, uint64_t handle, const std::string &name);
    // Frees every resource that is still alive and logs it as a leak. Called with the device idle, before the allocator dies.
    void releaseLeakedResources();
};

} // namespace stok
