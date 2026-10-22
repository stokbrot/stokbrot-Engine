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

bool GpuDevice::Impl::submitOneShot(const std::function<void(VkCommandBuffer)> &record, std::string &error) {
    std::lock_guard lock(uploadMutex);
    VkDevice vkDevice = device.device;
    if (uploadPool == VK_NULL_HANDLE) {
        VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        poolInfo.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT | VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        poolInfo.queueFamilyIndex = graphicsQueueFamily;
        VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        if (vkCreateCommandPool(vkDevice, &poolInfo, nullptr, &uploadPool) != VK_SUCCESS ||
            vkCreateFence(vkDevice, &fenceInfo, nullptr, &uploadFence) != VK_SUCCESS) {
            error = "cannot create the upload command pool and fence";
            return false;
        }
        setObjectName(VK_OBJECT_TYPE_COMMAND_POOL, reinterpret_cast<uint64_t>(uploadPool), "gpu.upload.pool");
        setObjectName(VK_OBJECT_TYPE_FENCE, reinterpret_cast<uint64_t>(uploadFence), "gpu.upload.fence");
    }
    VkCommandBufferAllocateInfo allocateInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocateInfo.commandPool = uploadPool;
    allocateInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocateInfo.commandBufferCount = 1;
    VkCommandBuffer commands = VK_NULL_HANDLE;
    if (vkAllocateCommandBuffers(vkDevice, &allocateInfo, &commands) != VK_SUCCESS) {
        error = "cannot allocate the upload command buffer";
        return false;
    }
    VkCommandBufferBeginInfo beginInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(commands, &beginInfo);
    record(commands);
    vkEndCommandBuffer(commands);

    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &commands;
    bool ok = false;
    const VkResult submitted = vkQueueSubmit(graphicsQueue, 1, &submit, uploadFence);
    if (submitted != VK_SUCCESS) {
        error = std::format("vkQueueSubmit failed (VkResult {})", static_cast<int>(submitted));
    } else {
        STOK_PROFILE_ZONE("wait for upload");
        vkWaitForFences(vkDevice, 1, &uploadFence, VK_TRUE, UINT64_MAX);
        vkResetFences(vkDevice, 1, &uploadFence);
        ok = true;
    }
    vkFreeCommandBuffers(vkDevice, uploadPool, 1, &commands);
    return ok;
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

    std::string message;
    const bool ok = impl_->submitOneShot(
        [&](VkCommandBuffer commands) {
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
        },
        message);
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

uint32_t GpuDevice::mipLevelCount(uint32_t width, uint32_t height) {
    uint32_t largest = width > height ? width : height;
    uint32_t levels = 0;
    while (largest != 0) {
        ++levels;
        largest >>= 1;
    }
    return levels;
}

bool GpuDevice::uploadToImage(GpuImageHandle dst, const void *pixels, uint64_t size, bool generateMips, std::string *error) {
    STOK_PROFILE_ZONE("GpuDevice uploadToImage");
    const auto start = std::chrono::steady_clock::now();
    auto fail = [&](std::string message) {
        message = std::format("cannot upload {} bytes to an image: {}", size, message);
        STOK_LOG_ERROR(Gpu, "{}", message);
        if (error != nullptr) {
            *error = std::move(message);
        }
        return false;
    };
    if (size == 0 || pixels == nullptr) {
        return fail("nothing to upload");
    }

    VkImage destination = VK_NULL_HANDLE;
    GpuImageDesc desc;
    {
        std::lock_guard lock(impl_->resourceMutex);
        const GpuImageData *image = impl_->images.get(dst);
        if (image == nullptr) {
            return fail("the destination image handle is null or stale");
        }
        desc = image->desc;
        destination = image->image;
    }
    if (!hasUsage(desc.usage, GpuImageUsage::TransferDst)) {
        return fail(std::format("image '{}' was not created with the TransferDst usage", desc.name));
    }
    if (desc.layers != 1) {
        return fail(std::format("image '{}' has {} layers: uploads fill single-layer images only", desc.name, desc.layers));
    }
    if (generateMips && desc.mipLevels > 1 && !hasUsage(desc.usage, GpuImageUsage::TransferSrc)) {
        return fail(std::format("image '{}' needs the TransferSrc usage to build its mip chain", desc.name));
    }
    if (!generateMips && desc.mipLevels != 1) {
        return fail(std::format("image '{}' has {} mip levels: only mip 0 would be filled (use generateMips)", desc.name, desc.mipLevels));
    }
    if (gpuFormatIsCompressed(desc.format)) {
        return fail(std::format("image '{}' is {}: block-compressed images are filled with uploadMipChain", desc.name, gpuFormatName(desc.format)));
    }
    const uint64_t expected = static_cast<uint64_t>(desc.width) * desc.height * gpuFormatBytesPerPixel(desc.format);
    if (size != expected) {
        return fail(std::format("image '{}' is {}x{} ({} bytes) but {} bytes were given", desc.name, desc.width, desc.height, expected, size));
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
        std::memcpy(buffer->mapped, pixels, size);
        vmaFlushAllocation(impl_->allocator, buffer->allocation, 0, VK_WHOLE_SIZE);
    }

    const uint32_t levels = desc.mipLevels;
    auto barrier = [&](VkCommandBuffer commands, uint32_t firstLevel, uint32_t levelCount, VkImageLayout from, VkImageLayout to,
                       VkPipelineStageFlags2 srcStage, VkAccessFlags2 srcAccess, VkPipelineStageFlags2 dstStage,
                       VkAccessFlags2 dstAccess) {
        VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        b.srcStageMask = srcStage;
        b.srcAccessMask = srcAccess;
        b.dstStageMask = dstStage;
        b.dstAccessMask = dstAccess;
        b.oldLayout = from;
        b.newLayout = to;
        b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = destination;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, firstLevel, levelCount, 0, 1};
        VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dependency.imageMemoryBarrierCount = 1;
        dependency.pImageMemoryBarriers = &b;
        vkCmdPipelineBarrier2(commands, &dependency);
    };
    constexpr VkPipelineStageFlags2 TRANSFER = VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_BLIT_BIT;

    std::string message;
    const bool ok = impl_->submitOneShot(
        [&](VkCommandBuffer commands) {
            barrier(commands, 0, levels, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_NONE, 0,
                    TRANSFER, VK_ACCESS_2_TRANSFER_WRITE_BIT);
            VkBufferImageCopy region{};
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {desc.width, desc.height, 1};
            vkCmdCopyBufferToImage(commands, stagingBuffer, destination, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

            int32_t width = static_cast<int32_t>(desc.width);
            int32_t height = static_cast<int32_t>(desc.height);
            for (uint32_t level = 1; level < levels; ++level) {
                // level - 1 is complete: make it a blit source, then fill `level` from it with a linear filter
                barrier(commands, level - 1, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, TRANSFER,
                        VK_ACCESS_2_TRANSFER_WRITE_BIT, TRANSFER, VK_ACCESS_2_TRANSFER_READ_BIT);
                const int32_t nextWidth = width > 1 ? width / 2 : 1;
                const int32_t nextHeight = height > 1 ? height / 2 : 1;
                VkImageBlit2 blitRegion{VK_STRUCTURE_TYPE_IMAGE_BLIT_2};
                blitRegion.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level - 1, 0, 1};
                blitRegion.srcOffsets[1] = {width, height, 1};
                blitRegion.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1};
                blitRegion.dstOffsets[1] = {nextWidth, nextHeight, 1};
                VkBlitImageInfo2 blit{VK_STRUCTURE_TYPE_BLIT_IMAGE_INFO_2};
                blit.srcImage = destination;
                blit.srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
                blit.dstImage = destination;
                blit.dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                blit.regionCount = 1;
                blit.pRegions = &blitRegion;
                blit.filter = VK_FILTER_LINEAR;
                vkCmdBlitImage2(commands, &blit);
                width = nextWidth;
                height = nextHeight;
            }
            // every level to the shader-read layout: the last one is still a blit destination, the others are blit sources
            if (levels > 1) {
                barrier(commands, 0, levels - 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, TRANSFER,
                        VK_ACCESS_2_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT);
            }
            barrier(commands, levels - 1, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, TRANSFER,
                    VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT);
        },
        message);
    destroyBuffer(staging); // the copy has finished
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

bool GpuDevice::uploadMipChain(GpuImageHandle dst, const void *data, uint64_t size, std::string *error) {
    STOK_PROFILE_ZONE("GpuDevice uploadMipChain");
    const auto start = std::chrono::steady_clock::now();
    auto fail = [&](std::string message) {
        message = std::format("cannot upload a {} byte mip chain to an image: {}", size, message);
        STOK_LOG_ERROR(Gpu, "{}", message);
        if (error != nullptr) {
            *error = std::move(message);
        }
        return false;
    };
    if (size == 0 || data == nullptr) {
        return fail("nothing to upload");
    }

    VkImage destination = VK_NULL_HANDLE;
    GpuImageDesc desc;
    {
        std::lock_guard lock(impl_->resourceMutex);
        const GpuImageData *image = impl_->images.get(dst);
        if (image == nullptr) {
            return fail("the destination image handle is null or stale");
        }
        desc = image->desc;
        destination = image->image;
    }
    if (!hasUsage(desc.usage, GpuImageUsage::TransferDst)) {
        return fail(std::format("image '{}' was not created with the TransferDst usage", desc.name));
    }
    if (desc.layers != 1) {
        return fail(std::format("image '{}' has {} layers: uploads fill single-layer images only", desc.name, desc.layers));
    }
    const uint64_t expected = gpuImageChainBytes(desc.format, desc.width, desc.height, desc.mipLevels);
    if (size != expected) {
        return fail(std::format("image '{}' is {}x{} {} with {} mip level(s), which is {} bytes, but {} bytes were given", desc.name,
                                desc.width, desc.height, gpuFormatName(desc.format), desc.mipLevels, expected, size));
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
        vmaFlushAllocation(impl_->allocator, buffer->allocation, 0, VK_WHOLE_SIZE);
    }

    const uint32_t levels = desc.mipLevels;
    std::string message;
    const bool ok = impl_->submitOneShot(
        [&](VkCommandBuffer commands) {
            auto barrier = [&](VkImageLayout from, VkImageLayout to, VkPipelineStageFlags2 srcStage, VkAccessFlags2 srcAccess,
                               VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess) {
                VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
                b.srcStageMask = srcStage;
                b.srcAccessMask = srcAccess;
                b.dstStageMask = dstStage;
                b.dstAccessMask = dstAccess;
                b.oldLayout = from;
                b.newLayout = to;
                b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                b.image = destination;
                b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, 1};
                VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
                dependency.imageMemoryBarrierCount = 1;
                dependency.pImageMemoryBarriers = &b;
                vkCmdPipelineBarrier2(commands, &dependency);
            };
            barrier(VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_NONE, 0, VK_PIPELINE_STAGE_2_COPY_BIT,
                    VK_ACCESS_2_TRANSFER_WRITE_BIT);
            std::vector<VkBufferImageCopy> regions(levels);
            uint64_t offset = 0;
            for (uint32_t level = 0; level < levels; ++level) {
                const uint32_t width = std::max(desc.width >> level, 1u);
                const uint32_t height = std::max(desc.height >> level, 1u);
                regions[level].bufferOffset = offset; // a multiple of the block size: every level is whole blocks
                regions[level].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1};
                regions[level].imageExtent = {width, height, 1};
                offset += gpuImageLevelBytes(desc.format, width, height);
            }
            vkCmdCopyBufferToImage(commands, stagingBuffer, destination, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, levels, regions.data());
            barrier(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT,
                    VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT);
        },
        message);
    destroyBuffer(staging); // the copy has finished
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
