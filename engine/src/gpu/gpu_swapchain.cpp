// The window's swapchain (Task 2.5). It is rebuilt (device idle, old swapchain handed to the driver as oldSwapchain) when the
// window's pixel size changes, when acquire or present report it out of date, and when the requested present mode changes.
// While the window has no area (minimized) frames still run but nothing is acquired or presented.
// Presenting itself happens in endFrame (gpu_frames.cpp); the renderer records the draw into the acquired image.
#include "stok/gpu/gpu_device.hpp"
#include "gpu/gpu_device_impl.hpp"

#include "stok/core/assert.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"

#include <algorithm>
#include <format>

STOK_DECLARE_LOG_CATEGORY(Gpu)

namespace stok {

namespace {

VkPresentModeKHR toVk(GpuPresentMode mode) {
    switch (mode) {
    case GpuPresentMode::Fifo: return VK_PRESENT_MODE_FIFO_KHR;
    case GpuPresentMode::FifoRelaxed: return VK_PRESENT_MODE_FIFO_RELAXED_KHR;
    case GpuPresentMode::Mailbox: return VK_PRESENT_MODE_MAILBOX_KHR;
    case GpuPresentMode::Immediate: return VK_PRESENT_MODE_IMMEDIATE_KHR;
    }
    return VK_PRESENT_MODE_FIFO_KHR;
}

GpuFormat toGpuFormat(VkFormat format) {
    return format == VK_FORMAT_R8G8B8A8_SRGB ? GpuFormat::Rgba8Srgb : GpuFormat::Bgra8Srgb;
}

// The size the swapchain should have now, from the surface (0x0 while the window is minimized).
VkExtent2D surfaceExtent(VkPhysicalDevice physical, const GpuSwapchain &sc, VkSurfaceCapabilitiesKHR *capsOut) {
    VkSurfaceCapabilitiesKHR caps{};
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical, sc.surface, &caps);
    if (capsOut != nullptr) {
        *capsOut = caps;
    }
    if (caps.currentExtent.width != 0xFFFFFFFFu) {
        return caps.currentExtent; // Windows: always this
    }
    int width = 0;
    int height = 0;
    SDL_GetWindowSizeInPixels(sc.window, &width, &height);
    return {std::clamp(static_cast<uint32_t>(std::max(width, 0)), caps.minImageExtent.width, caps.maxImageExtent.width),
            std::clamp(static_cast<uint32_t>(std::max(height, 0)), caps.minImageExtent.height, caps.maxImageExtent.height)};
}

} // namespace

const char *gpuPresentModeName(GpuPresentMode mode) {
    switch (mode) {
    case GpuPresentMode::Fifo: return "fifo";
    case GpuPresentMode::FifoRelaxed: return "fifo_relaxed";
    case GpuPresentMode::Mailbox: return "mailbox";
    case GpuPresentMode::Immediate: return "immediate";
    }
    return "invalid";
}

bool gpuPresentModeFromName(std::string_view name, GpuPresentMode *out) {
    for (GpuPresentMode mode : {GpuPresentMode::Fifo, GpuPresentMode::FifoRelaxed, GpuPresentMode::Mailbox, GpuPresentMode::Immediate}) {
        if (name == gpuPresentModeName(mode)) {
            if (out != nullptr) {
                *out = mode;
            }
            return true;
        }
    }
    return false;
}

bool GpuDevice::Impl::createSwapchainObjects(std::string &error) {
    for (VkSemaphore &semaphore : swapchain->imageAvailable) {
        VkSemaphoreCreateInfo semaphoreInfo{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        if (VkResult result = vkCreateSemaphore(device.device, &semaphoreInfo, nullptr, &semaphore); result != VK_SUCCESS) {
            error = std::format("cannot create the image-available semaphore (VkResult {})", static_cast<int>(result));
            return false;
        }
    }
    return true;
}

void GpuDevice::Impl::destroySwapchain() {
    if (!swapchain) {
        return;
    }
    GpuSwapchain &sc = *swapchain;
    for (VkImageView view : sc.views) {
        vkDestroyImageView(device.device, view, nullptr);
    }
    for (VkSemaphore semaphore : sc.renderDone) {
        vkDestroySemaphore(device.device, semaphore, nullptr);
    }
    for (VkSemaphore semaphore : sc.imageAvailable) {
        if (semaphore != VK_NULL_HANDLE) {
            vkDestroySemaphore(device.device, semaphore, nullptr);
        }
    }
    if (sc.handle != VK_NULL_HANDLE) {
        vkDestroySwapchainKHR(device.device, sc.handle, nullptr);
    }
    if (sc.surface != VK_NULL_HANDLE) {
        vkDestroySurfaceKHR(instance.instance, sc.surface, nullptr);
    }
    swapchain.reset();
}

// Builds a swapchain for the surface's current size, replacing the old one. Sets *hasArea false (and changes nothing)
// when the surface has no area. False only when Vulkan fails.
bool GpuDevice::Impl::rebuildSwapchain(bool *hasArea) {
    STOK_PROFILE_ZONE("rebuild swapchain");
    GpuSwapchain &sc = *swapchain;
    VkSurfaceCapabilitiesKHR caps{};
    const VkExtent2D extent = surfaceExtent(device.physical_device.physical_device, sc, &caps);
    *hasArea = extent.width > 0 && extent.height > 0;
    if (!*hasArea) {
        return true;
    }
    const VkPhysicalDevice physical = device.physical_device.physical_device;
    vkDeviceWaitIdle(device.device); // nothing may still use the old images, views or semaphores

    uint32_t count = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(physical, sc.surface, &count, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(count);
    vkGetPhysicalDeviceSurfaceFormatsKHR(physical, sc.surface, &count, formats.data());
    VkSurfaceFormatKHR chosenFormat = formats.empty() ? VkSurfaceFormatKHR{} : formats[0];
    bool srgb = false;
    for (VkFormat wanted : {VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_R8G8B8A8_SRGB}) {
        for (const VkSurfaceFormatKHR &candidate : formats) {
            if (candidate.format == wanted && candidate.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
                chosenFormat = candidate;
                srgb = true;
                break;
            }
        }
        if (srgb) {
            break;
        }
    }
    if (!srgb) {
        STOK_LOG_WARN(Gpu, "the surface has no 8-bit sRGB format; using format {}, colours will look wrong", static_cast<int>(chosenFormat.format));
    }

    vkGetPhysicalDeviceSurfacePresentModesKHR(physical, sc.surface, &count, nullptr);
    std::vector<VkPresentModeKHR> modes(count);
    vkGetPhysicalDeviceSurfacePresentModesKHR(physical, sc.surface, &count, modes.data());
    GpuPresentMode usedMode = GpuPresentMode::Fifo; // always supported
    if (std::find(modes.begin(), modes.end(), toVk(sc.requestedMode)) != modes.end()) {
        usedMode = sc.requestedMode;
    } else {
        STOK_LOG_WARN(Gpu, "present mode {} is not supported here, using fifo", gpuPresentModeName(sc.requestedMode));
    }

    uint32_t imageCount = std::max(3u, caps.minImageCount + 1); // 3 so mailbox can run
    if (caps.maxImageCount > 0) {
        imageCount = std::min(imageCount, caps.maxImageCount);
    }
    STOK_ASSERT((caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT) != 0, "the swapchain cannot be a blit target");

    VkSwapchainCreateInfoKHR createInfo{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    createInfo.surface = sc.surface;
    createInfo.minImageCount = imageCount;
    createInfo.imageFormat = chosenFormat.format;
    createInfo.imageColorSpace = chosenFormat.colorSpace;
    createInfo.imageExtent = extent;
    createInfo.imageArrayLayers = 1;
    createInfo.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    createInfo.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    createInfo.preTransform = caps.currentTransform;
    createInfo.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    createInfo.presentMode = toVk(usedMode);
    createInfo.clipped = VK_TRUE;
    createInfo.oldSwapchain = sc.handle;
    VkSwapchainKHR created = VK_NULL_HANDLE;
    const VkResult result = vkCreateSwapchainKHR(device.device, &createInfo, nullptr, &created);
    if (result != VK_SUCCESS) {
        STOK_LOG_ERROR(Gpu, "cannot create the swapchain (VkResult {})", static_cast<int>(result));
        return false;
    }

    const bool first = sc.handle == VK_NULL_HANDLE;
    for (VkImageView view : sc.views) {
        vkDestroyImageView(device.device, view, nullptr);
    }
    for (VkSemaphore semaphore : sc.renderDone) {
        vkDestroySemaphore(device.device, semaphore, nullptr);
    }
    sc.views.clear();
    sc.renderDone.clear();
    if (sc.handle != VK_NULL_HANDLE) {
        vkDestroySwapchainKHR(device.device, sc.handle, nullptr);
    }
    sc.handle = created;
    sc.format = chosenFormat.format;
    sc.extent = extent;
    sc.mode = usedMode;
    sc.dirty = false;

    vkGetSwapchainImagesKHR(device.device, sc.handle, &count, nullptr);
    sc.images.resize(count);
    vkGetSwapchainImagesKHR(device.device, sc.handle, &count, sc.images.data());
    for (VkImage image : sc.images) {
        VkImageViewCreateInfo viewInfo{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        viewInfo.image = image;
        viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        viewInfo.format = sc.format;
        viewInfo.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkImageView view = VK_NULL_HANDLE;
        vkCreateImageView(device.device, &viewInfo, nullptr, &view);
        sc.views.push_back(view);
        VkSemaphoreCreateInfo semaphoreInfo{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VkSemaphore semaphore = VK_NULL_HANDLE;
        vkCreateSemaphore(device.device, &semaphoreInfo, nullptr, &semaphore);
        sc.renderDone.push_back(semaphore);
    }
    for (size_t i = 0; i < sc.images.size(); ++i) {
        setObjectName(VK_OBJECT_TYPE_IMAGE, reinterpret_cast<uint64_t>(sc.images[i]), std::format("swapchain.image{}", i));
    }

    sc.counters.width = extent.width;
    sc.counters.height = extent.height;
    sc.counters.imageCount = count;
    sc.counters.format = toGpuFormat(sc.format);
    sc.counters.mode = usedMode;
    if (!first) {
        ++sc.counters.recreations;
    }
    STOK_LOG_INFO(Gpu, "swapchain {}x{}, {} images, {}, present mode {}{}", extent.width, extent.height, count,
                  gpuFormatName(sc.counters.format), gpuPresentModeName(usedMode), first ? "" : " (recreated)");
    return true;
}

bool GpuDevice::hasSwapchain() const { return impl_->swapchain != nullptr; }

void GpuDevice::setPresentMode(GpuPresentMode mode) {
    if (impl_->swapchain) {
        impl_->swapchain->requestedMode = mode;
    }
}

GpuSwapchainInfo GpuDevice::swapchainInfo() const {
    return impl_->swapchain ? impl_->swapchain->counters : GpuSwapchainInfo{};
}

bool GpuDevice::acquireSwapchainImage() {
    STOK_PROFILE_ZONE("acquire swapchain image");
    STOK_ASSERT(impl_->frameOpen, "acquireSwapchainImage needs an open frame");
    if (!impl_->swapchain) {
        return false;
    }
    GpuSwapchain &sc = *impl_->swapchain;
    STOK_ASSERT(!sc.acquiredThisFrame, "acquireSwapchainImage called twice in one frame");
    const VkPhysicalDevice physical = impl_->device.physical_device.physical_device;

    for (int attempt = 0; attempt < 4; ++attempt) {
        const VkExtent2D wanted = surfaceExtent(physical, sc, nullptr);
        if (wanted.width == 0 || wanted.height == 0) {
            ++sc.counters.skipped;
            sc.counters.exists = false;
            return false;
        }
        if (sc.handle == VK_NULL_HANDLE || sc.dirty || wanted.width != sc.extent.width || wanted.height != sc.extent.height ||
            sc.requestedMode != sc.builtForMode) {
            sc.builtForMode = sc.requestedMode;
            bool hasArea = false;
            if (!impl_->rebuildSwapchain(&hasArea) || !hasArea) {
                sc.counters.exists = false;
                return false;
            }
        }
        const VkResult result = vkAcquireNextImageKHR(impl_->device.device, sc.handle, UINT64_MAX,
                                                      sc.imageAvailable[impl_->currentSlot], VK_NULL_HANDLE, &sc.imageIndex);
        if (result == VK_ERROR_OUT_OF_DATE_KHR) {
            ++sc.counters.outOfDate;
            sc.dirty = true;
            continue;
        }
        if (result == VK_SUBOPTIMAL_KHR) {
            ++sc.counters.suboptimal;
            sc.dirty = true; // usable now, rebuilt at the next acquire
        } else if (result != VK_SUCCESS) {
            STOK_LOG_ERROR(Gpu, "vkAcquireNextImageKHR failed (VkResult {})", static_cast<int>(result));
            return false;
        }
        sc.acquiredThisFrame = true;
        sc.counters.exists = true;
        ++sc.counters.acquired;
        return true;
    }
    STOK_LOG_WARN(Gpu, "the swapchain was out of date four times in a row; no image this frame");
    return false;
}

} // namespace stok
