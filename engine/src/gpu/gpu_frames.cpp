// Frames in flight and the deletion queue (Task 2.3). One timeline semaphore counts submitted frames; frame N (counting
// from 0) uses slot N % FRAMES_IN_FLIGHT and signals value N + 1. beginFrame(N) therefore waits for the value the slot's
// previous frame signaled, and that wait is also what makes the slot's deletion queue safe to run.
#include "stok/gpu/gpu_device.hpp"
#include "gpu/gpu_device_impl.hpp"

#include "stok/core/assert.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"

#include <algorithm>
#include <format>

STOK_DECLARE_LOG_CATEGORY(Gpu)

namespace stok {

bool GpuDevice::Impl::createFrames(std::string &error) {
    VkSemaphoreTypeCreateInfo typeInfo{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
    typeInfo.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    typeInfo.initialValue = 0;
    VkSemaphoreCreateInfo semaphoreInfo{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    semaphoreInfo.pNext = &typeInfo;
    if (VkResult result = vkCreateSemaphore(device.device, &semaphoreInfo, nullptr, &timeline); result != VK_SUCCESS) {
        error = std::format("cannot create the frame semaphore (VkResult {})", static_cast<int>(result));
        return false;
    }
    // timestamps need a non-zero number of valid bits on the graphics queue and a device that times graphics and compute alike
    const std::vector<VkQueueFamilyProperties> families = device.physical_device.get_queue_families();
    const uint32_t validBits = graphicsQueueFamily < families.size() ? families[graphicsQueueFamily].timestampValidBits : 0;
    timestampsSupported = validBits > 0 && device.physical_device.properties.limits.timestampComputeAndGraphics == VK_TRUE;
    timestampPeriodNs = static_cast<double>(device.physical_device.properties.limits.timestampPeriod);
    timestampMask = validBits >= 64 ? ~0ull : ((1ull << validBits) - 1);
    for (GpuFrameSlot &slot : frames) {
        if (timestampsSupported) {
            VkQueryPoolCreateInfo queryInfo{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
            queryInfo.queryType = VK_QUERY_TYPE_TIMESTAMP;
            queryInfo.queryCount = GpuDevice::MAX_PASSES * 2;
            if (VkResult result = vkCreateQueryPool(device.device, &queryInfo, nullptr, &slot.queries); result != VK_SUCCESS) {
                error = std::format("cannot create a timestamp query pool (VkResult {})", static_cast<int>(result));
                return false;
            }
        }
        VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        poolInfo.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT; // re-recorded every frame
        poolInfo.queueFamilyIndex = graphicsQueueFamily;
        if (VkResult result = vkCreateCommandPool(device.device, &poolInfo, nullptr, &slot.pool); result != VK_SUCCESS) {
            error = std::format("cannot create a frame command pool (VkResult {})", static_cast<int>(result));
            return false;
        }
        VkCommandBufferAllocateInfo allocInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        allocInfo.commandPool = slot.pool;
        allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocInfo.commandBufferCount = 1;
        if (VkResult result = vkAllocateCommandBuffers(device.device, &allocInfo, &slot.commands); result != VK_SUCCESS) {
            error = std::format("cannot allocate a frame command buffer (VkResult {})", static_cast<int>(result));
            return false;
        }
    }
    return true;
}

void GpuDevice::Impl::destroyFrames() {
    for (GpuFrameSlot &slot : frames) {
        if (slot.queries != VK_NULL_HANDLE) {
            vkDestroyQueryPool(device.device, slot.queries, nullptr);
        }
        if (slot.pool != VK_NULL_HANDLE) {
            vkDestroyCommandPool(device.device, slot.pool, nullptr); // frees its command buffer too
        }
        slot = {};
    }
    if (timeline != VK_NULL_HANDLE) {
        vkDestroySemaphore(device.device, timeline, nullptr);
        timeline = VK_NULL_HANDLE;
    }
}

void GpuDevice::Impl::runAllDeletions() {
    for (GpuFrameSlot &slot : frames) {
        std::vector<std::function<void()>> work;
        {
            std::lock_guard lock(deletionMutex);
            work.swap(slot.deletions);
            pendingDeletions -= static_cast<int64_t>(work.size());
            executedDeletions += static_cast<int64_t>(work.size());
        }
        for (auto &function : work) {
            function();
        }
    }
}

// Reads the timestamps of the passes recorded into `slot`; its frame must be finished.
void GpuDevice::Impl::resolveSlot(GpuFrameSlot &slot) {
    if (!slot.timingsPending || slot.queries == VK_NULL_HANDLE) {
        slot.timingsPending = false;
        return;
    }
    slot.timingsPending = false;
    const uint32_t count = static_cast<uint32_t>(std::min<size_t>(slot.passNames.size(), GpuDevice::MAX_PASSES));
    if (count == 0) {
        return;
    }
    uint64_t ticks[GpuDevice::MAX_PASSES * 2] = {};
    const VkResult result = vkGetQueryPoolResults(device.device, slot.queries, 0, count * 2, sizeof(ticks), ticks, sizeof(uint64_t),
                                                  VK_QUERY_RESULT_64_BIT);
    if (result != VK_SUCCESS) {
        return; // not available: the pass was never closed
    }
    for (uint32_t i = 0; i < count; ++i) {
        const uint64_t elapsed = (ticks[i * 2 + 1] - ticks[i * 2]) & timestampMask;
        const double ms = static_cast<double>(elapsed) * timestampPeriodNs * 1e-6;
        auto found = std::find_if(passStats.begin(), passStats.end(), [&](const PassStat &stat) { return stat.name == slot.passNames[i]; });
        if (found == passStats.end()) {
            passStats.push_back({slot.passNames[i]});
            found = passStats.end() - 1;
        }
        found->lastMs = ms;
        found->totalMs += ms;
        found->samples += 1;
    }
}

void GpuDevice::Impl::resolveFinished() {
    uint64_t finished = 0;
    vkGetSemaphoreCounterValue(device.device, timeline, &finished);
    for (uint32_t i = 0; i < GpuDevice::FRAMES_IN_FLIGHT; ++i) {
        GpuFrameSlot &slot = frames[i];
        if (frameOpen && i == currentSlot) {
            continue; // being recorded: its submittedValue is the previous frame's
        }
        if (slot.timingsPending && slot.submittedValue != 0 && finished >= slot.submittedValue) {
            resolveSlot(slot);
        }
    }
}

void GpuDevice::beginPass(const char *name) {
    STOK_ASSERT(impl_->frameOpen, "beginPass needs an open frame");
    STOK_ASSERT(impl_->openPass < 0, "beginPass inside a pass: passes do not nest");
    GpuFrameSlot &slot = impl_->frames[impl_->currentSlot];
    const VkCommandBuffer commands = slot.commands;
    if (impl_->debugUtils) {
        VkDebugUtilsLabelEXT label{VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT};
        label.pLabelName = name;
        vkCmdBeginDebugUtilsLabelEXT(commands, &label);
    }
    const uint32_t index = static_cast<uint32_t>(slot.passNames.size());
    slot.passNames.emplace_back(name);
    impl_->openPass = static_cast<int>(index);
    if (slot.queries != VK_NULL_HANDLE && index < MAX_PASSES) {
        vkCmdWriteTimestamp2(commands, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, slot.queries, index * 2);
    }
}

void GpuDevice::endPass() {
    STOK_ASSERT(impl_->frameOpen && impl_->openPass >= 0, "endPass without beginPass");
    GpuFrameSlot &slot = impl_->frames[impl_->currentSlot];
    const uint32_t index = static_cast<uint32_t>(impl_->openPass);
    if (slot.queries != VK_NULL_HANDLE && index < MAX_PASSES) {
        vkCmdWriteTimestamp2(slot.commands, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, slot.queries, index * 2 + 1);
        slot.timingsPending = true;
    }
    if (impl_->debugUtils) {
        vkCmdEndDebugUtilsLabelEXT(slot.commands);
    }
    impl_->openPass = -1;
}

std::vector<GpuPassTime> GpuDevice::passTimes() const {
    impl_->resolveFinished();
    std::vector<GpuPassTime> times;
    for (const GpuDevice::Impl::PassStat &stat : impl_->passStats) {
        times.push_back({stat.name, stat.lastMs, stat.samples > 0 ? stat.totalMs / static_cast<double>(stat.samples) : 0.0, stat.samples});
    }
    return times;
}

bool GpuDevice::timestampsSupported() const { return impl_->timestampsSupported; }

void GpuDevice::beginFrame() {
    STOK_PROFILE_ZONE("GpuDevice beginFrame");
    STOK_ASSERT(!impl_->frameOpen, "beginFrame called twice without endFrame");
    const uint32_t slotIndex = static_cast<uint32_t>(impl_->framesBegun % FRAMES_IN_FLIGHT);
    GpuFrameSlot &slot = impl_->frames[slotIndex];

    if (slot.submittedValue != 0) {
        STOK_PROFILE_ZONE("wait for frame slot");
        VkSemaphoreWaitInfo waitInfo{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
        waitInfo.semaphoreCount = 1;
        waitInfo.pSemaphores = &impl_->timeline;
        waitInfo.pValues = &slot.submittedValue;
        const VkResult result = vkWaitSemaphores(impl_->device.device, &waitInfo, UINT64_MAX);
        STOK_ASSERT(result == VK_SUCCESS, "waiting for the frame semaphore failed (VkResult {})", static_cast<int>(result));
    }

    impl_->resolveSlot(slot); // its previous frame is finished: keep that frame's pass times

    // The GPU finished every frame up to the slot's previous one, so what was retired during it can go.
    std::vector<std::function<void()>> work;
    {
        std::lock_guard lock(impl_->deletionMutex);
        work.swap(slot.deletions);
        impl_->currentSlot = slotIndex;
        impl_->pendingDeletions -= static_cast<int64_t>(work.size());
        impl_->executedDeletions += static_cast<int64_t>(work.size());
    }
    {
        STOK_PROFILE_ZONE("run deletion queue");
        for (auto &function : work) {
            function();
        }
    }

    vkResetCommandPool(impl_->device.device, slot.pool, 0);
    VkCommandBufferBeginInfo beginInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(slot.commands, &beginInfo);
    slot.passNames.clear();
    if (slot.queries != VK_NULL_HANDLE) {
        vkCmdResetQueryPool(slot.commands, slot.queries, 0, MAX_PASSES * 2);
    }
    impl_->openPass = -1;
    impl_->frameOpen = true;
    ++impl_->framesBegun;
}

void GpuDevice::endFrame() {
    STOK_PROFILE_ZONE("GpuDevice endFrame");
    STOK_ASSERT(impl_->frameOpen, "endFrame called without beginFrame");
    STOK_ASSERT(impl_->openPass < 0, "endFrame inside a pass: endPass is missing"); 
    GpuFrameSlot &slot = impl_->frames[impl_->currentSlot];
    vkEndCommandBuffer(slot.commands);

    const uint64_t value = impl_->framesBegun; // frame N signals N + 1; framesBegun is N + 1 here
    VkCommandBufferSubmitInfo commandInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    commandInfo.commandBuffer = slot.commands;
    VkSemaphoreSubmitInfo signalInfo{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    signalInfo.semaphore = impl_->timeline;
    signalInfo.value = value;
    signalInfo.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    VkSemaphoreSubmitInfo signals[2] = {signalInfo, {}};
    VkSemaphoreSubmitInfo waitInfo{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    VkSubmitInfo2 submitInfo{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    submitInfo.commandBufferInfoCount = 1;
    submitInfo.pCommandBufferInfos = &commandInfo;
    submitInfo.signalSemaphoreInfoCount = 1;
    GpuSwapchain *swapchain = impl_->swapchain.get();
    const bool presenting = swapchain != nullptr && swapchain->acquiredThisFrame;
    if (presenting) { // wait for the image, signal that the frame is drawn (the present waits for that)
        waitInfo.semaphore = swapchain->imageAvailable[impl_->currentSlot];
        waitInfo.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        submitInfo.waitSemaphoreInfoCount = 1;
        submitInfo.pWaitSemaphoreInfos = &waitInfo;
        signals[1] = {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
        signals[1].semaphore = swapchain->renderDone[swapchain->imageIndex];
        signals[1].stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        submitInfo.signalSemaphoreInfoCount = 2;
    }
    submitInfo.pSignalSemaphoreInfos = signals;
    const VkResult result = vkQueueSubmit2(impl_->graphicsQueue, 1, &submitInfo, VK_NULL_HANDLE);
    STOK_ASSERT(result == VK_SUCCESS, "vkQueueSubmit2 failed (VkResult {})", static_cast<int>(result));
    slot.submittedValue = value;
    impl_->frameOpen = false;
    ++impl_->framesSubmitted;

    if (presenting) {
        STOK_PROFILE_ZONE("present");
        VkPresentInfoKHR presentInfo{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        presentInfo.waitSemaphoreCount = 1;
        presentInfo.pWaitSemaphores = &swapchain->renderDone[swapchain->imageIndex];
        presentInfo.swapchainCount = 1;
        presentInfo.pSwapchains = &swapchain->handle;
        presentInfo.pImageIndices = &swapchain->imageIndex;
        const VkResult presented = vkQueuePresentKHR(impl_->graphicsQueue, &presentInfo);
        swapchain->acquiredThisFrame = false;
        if (presented == VK_SUCCESS) {
            ++swapchain->counters.presented;
        } else if (presented == VK_SUBOPTIMAL_KHR) {
            ++swapchain->counters.presented;
            ++swapchain->counters.suboptimal;
            swapchain->dirty = true;
        } else if (presented == VK_ERROR_OUT_OF_DATE_KHR) {
            ++swapchain->counters.outOfDate; // the image was not shown; the window changed under us
            swapchain->dirty = true;
        } else {
            STOK_ASSERT(false, "vkQueuePresentKHR failed (VkResult {})", static_cast<int>(presented));
        }
    }
}

void GpuDevice::Impl::defer(std::function<void()> function) {
    std::lock_guard lock(deletionMutex);
    frames[currentSlot].deletions.push_back(std::move(function));
    ++pendingDeletions;
}

uint32_t GpuDevice::frameSlot() const {
    std::lock_guard lock(impl_->deletionMutex);
    return impl_->currentSlot;
}

int64_t GpuDevice::framesSubmitted() const { return impl_->framesSubmitted; }

void GpuDevice::waitIdle() { vkDeviceWaitIdle(impl_->device.device); }

bool GpuDevice::retireBuffer(GpuBufferHandle handle) {
    STOK_PROFILE_ZONE("GpuDevice retireBuffer");
    GpuBufferData data;
    {
        std::lock_guard lock(impl_->resourceMutex);
        const GpuBufferData *found = impl_->buffers.get(handle);
        if (found == nullptr) {
            return false;
        }
        data = *found;
        const int tag = static_cast<int>(data.desc.tag);
        impl_->live.bytes[tag] -= static_cast<int64_t>(data.bytes);
        impl_->live.count[tag] -= 1;
        impl_->live.liveBuffers -= 1;
        impl_->buffers.destroy(handle);
    }
    VmaAllocator allocator = impl_->allocator;
    std::lock_guard lock(impl_->deletionMutex);
    impl_->frames[impl_->currentSlot].deletions.push_back(
        [allocator, data] { vmaDestroyBuffer(allocator, data.buffer, data.allocation); });
    ++impl_->pendingDeletions;
    return true;
}

bool GpuDevice::retireImage(GpuImageHandle handle) {
    STOK_PROFILE_ZONE("GpuDevice retireImage");
    GpuImageData data;
    {
        std::lock_guard lock(impl_->resourceMutex);
        const GpuImageData *found = impl_->images.get(handle);
        if (found == nullptr) {
            return false;
        }
        data = *found;
        const int tag = static_cast<int>(data.desc.tag);
        impl_->live.bytes[tag] -= static_cast<int64_t>(data.bytes);
        impl_->live.count[tag] -= 1;
        impl_->live.liveImages -= 1;
        impl_->images.destroy(handle);
    }
    VmaAllocator allocator = impl_->allocator;
    std::lock_guard lock(impl_->deletionMutex);
    impl_->frames[impl_->currentSlot].deletions.push_back(
        [allocator, data] { vmaDestroyImage(allocator, data.image, data.allocation); });
    ++impl_->pendingDeletions;
    return true;
}

int64_t GpuDevice::pendingDeletions() const {
    std::lock_guard lock(impl_->deletionMutex);
    return impl_->pendingDeletions;
}

int64_t GpuDevice::executedDeletions() const {
    std::lock_guard lock(impl_->deletionMutex);
    return impl_->executedDeletions;
}

bool GpuDevice::debugFillBuffer(GpuBufferHandle handle, uint32_t value) {
    if (!impl_->frameOpen) {
        return false;
    }
    VkBuffer buffer = VK_NULL_HANDLE;
    {
        std::lock_guard lock(impl_->resourceMutex);
        const GpuBufferData *data = impl_->buffers.get(handle);
        if (data == nullptr) {
            return false;
        }
        buffer = data->buffer;
    }
    vkCmdFillBuffer(impl_->frames[impl_->currentSlot].commands, buffer, 0, VK_WHOLE_SIZE, value);
    return true;
}

} // namespace stok
