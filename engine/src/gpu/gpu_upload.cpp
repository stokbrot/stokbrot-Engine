// The upload path (Task 2.7): data goes into a temporary Upload-memory staging buffer, a one-shot command buffer copies it to
// the destination, and the call returns once the copy is finished. Simple and synchronous on purpose; an asynchronous
// transfer queue can replace it behind the same call when loading needs it.
#include "stok/gpu/gpu_device.hpp"
#include "gpu/gpu_device_impl.hpp"

#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"

#include <chrono>
#include <cstring>
#include <format>

STOK_DECLARE_LOG_CATEGORY(Gpu)

namespace stok {

void GpuDevice::Impl::destroyUpload() {
    std::lock_guard lock(uploadMutex);
    if (uploadFence != VK_NULL_HANDLE) {
        vkDestroyFence(device.device, uploadFence, nullptr);
        uploadFence = VK_NULL_HANDLE;
    }
    if (uploadPool != VK_NULL_HANDLE) {
        vkDestroyCommandPool(device.device, uploadPool, nullptr);
        uploadPool = VK_NULL_HANDLE;
    }
}

bool GpuDevice::uploadToBuffer(GpuBufferHandle dst, uint64_t dstOffset, const void *data, uint64_t size, std::string *error) {
    STOK_PROFILE_ZONE("GpuDevice uploadToBuffer");
    const auto start = std::chrono::steady_clock::now();
    auto fail = [&](std::string message) {
        message = std::format("cannot upload {} bytes: {}", size, message);
        STOK_LOG_ERROR(Gpu, "{}", message);
        if (error != nullptr) {
            *error = std::move(message);
        }
        return false;
    };
    if (size == 0 || data == nullptr) {
        return fail("nothing to upload");
    }

    VkBuffer destination = VK_NULL_HANDLE;
    {
        std::lock_guard lock(impl_->resourceMutex);
        const GpuBufferData *buffer = impl_->buffers.get(dst);
        if (buffer == nullptr) {
            return fail("the destination buffer handle is null or stale");
        }
        if (!hasUsage(buffer->desc.usage, GpuBufferUsage::TransferDst)) {
            return fail(std::format("buffer '{}' was not created with the TransferDst usage", buffer->desc.name));
        }
        if (dstOffset > buffer->desc.size || size > buffer->desc.size - dstOffset) {
            return fail(std::format("range {}..{} is outside buffer '{}' ({} bytes)", dstOffset, dstOffset + size,
                                    buffer->desc.name, buffer->desc.size));
        }
        destination = buffer->buffer;
    }

    GpuBufferDesc stagingDesc;
    stagingDesc.size = size;
    stagingDesc.usage = GpuBufferUsage::TransferSrc;
    stagingDesc.location = GpuMemoryLocation::Upload;
    stagingDesc.tag = GpuMemoryTag::Staging;
    stagingDesc.name = "upload.staging";
    std::string stagingError;
    const GpuBufferHandle staging = createBuffer(stagingDesc, &stagingError);
    if (staging.isNull()) {
        return fail(stagingError);
    }
    VkBuffer stagingBuffer = VK_NULL_HANDLE;
    {
        std::lock_guard lock(impl_->resourceMutex);
        const GpuBufferData *buffer = impl_->buffers.get(staging);
        stagingBuffer = buffer->buffer;
        std::memcpy(buffer->mapped, data, size);
        vmaFlushAllocation(impl_->allocator, buffer->allocation, 0, VK_WHOLE_SIZE); // no-op on coherent memory
    }

    bool ok = false;
    std::string message;
    {
        std::lock_guard lock(impl_->uploadMutex);
        VkDevice vkDevice = impl_->device.device;
        if (impl_->uploadPool == VK_NULL_HANDLE) {
            VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
            poolInfo.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT | VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
            poolInfo.queueFamilyIndex = impl_->graphicsQueueFamily;
            VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            if (vkCreateCommandPool(vkDevice, &poolInfo, nullptr, &impl_->uploadPool) != VK_SUCCESS ||
                vkCreateFence(vkDevice, &fenceInfo, nullptr, &impl_->uploadFence) != VK_SUCCESS) {
                message = "cannot create the upload command pool and fence";
            } else {
                impl_->setObjectName(VK_OBJECT_TYPE_COMMAND_POOL, reinterpret_cast<uint64_t>(impl_->uploadPool), "gpu.upload.pool");
                impl_->setObjectName(VK_OBJECT_TYPE_FENCE, reinterpret_cast<uint64_t>(impl_->uploadFence), "gpu.upload.fence");
            }
        }
        if (message.empty()) {
            VkCommandBufferAllocateInfo allocateInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
            allocateInfo.commandPool = impl_->uploadPool;
            allocateInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            allocateInfo.commandBufferCount = 1;
            VkCommandBuffer commands = VK_NULL_HANDLE;
            if (vkAllocateCommandBuffers(vkDevice, &allocateInfo, &commands) != VK_SUCCESS) {
                message = "cannot allocate the upload command buffer";
            } else {
                VkCommandBufferBeginInfo beginInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
                beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
                vkBeginCommandBuffer(commands, &beginInfo);
                const VkBufferCopy region{0, dstOffset, size};
                vkCmdCopyBuffer(commands, stagingBuffer, destination, 1, &region);
                // make the copy visible to every later read of the buffer (vertex, index, shader storage, another copy)
                VkBufferMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
                barrier.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
                barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
                barrier.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
                barrier.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
                barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                barrier.buffer = destination;
                barrier.offset = dstOffset;
                barrier.size = size;
                VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
                dependency.bufferMemoryBarrierCount = 1;
                dependency.pBufferMemoryBarriers = &barrier;
                vkCmdPipelineBarrier2(commands, &dependency);
                vkEndCommandBuffer(commands);

                VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
                submit.commandBufferCount = 1;
                submit.pCommandBuffers = &commands;
                const VkResult submitted = vkQueueSubmit(impl_->graphicsQueue, 1, &submit, impl_->uploadFence);
                if (submitted != VK_SUCCESS) {
                    message = std::format("vkQueueSubmit failed (VkResult {})", static_cast<int>(submitted));
                } else {
                    STOK_PROFILE_ZONE("wait for upload");
                    vkWaitForFences(vkDevice, 1, &impl_->uploadFence, VK_TRUE, UINT64_MAX);
                    vkResetFences(vkDevice, 1, &impl_->uploadFence);
                    ok = true;
                }
                vkFreeCommandBuffers(vkDevice, impl_->uploadPool, 1, &commands);
            }
        }
    }
    destroyBuffer(staging); // the copy has finished, so the staging memory is free to go
    if (!ok) {
        return fail(message);
    }

    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    std::lock_guard lock(impl_->uploadMutex);
    impl_->uploadStats.uploads += 1;
    impl_->uploadStats.bytes += static_cast<int64_t>(size);
    impl_->uploadStats.seconds += seconds;
    return true;
}

GpuUploadStats GpuDevice::uploadStats() const {
    std::lock_guard lock(impl_->uploadMutex);
    return impl_->uploadStats;
}

uint64_t GpuDevice::bufferAddress(GpuBufferHandle handle) const {
    std::lock_guard lock(impl_->resourceMutex);
    const GpuBufferData *data = impl_->buffers.get(handle);
    return data != nullptr ? static_cast<uint64_t>(data->address) : 0;
}

} // namespace stok
