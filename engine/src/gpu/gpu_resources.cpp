#include "gpu/gpu_device_impl.hpp"
#include "stok/core/frame_stats.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <format>
#include <vector>

STOK_DECLARE_LOG_CATEGORY(Gpu)

namespace stok {

namespace {

std::atomic<int64_t> g_leakedResources{0};

constexpr const char *TAG_NAMES[GPU_MEMORY_TAG_COUNT] = {"staging", "geometry", "texture", "rendertarget", "readback", "misc"};

VkBufferUsageFlags toVk(GpuBufferUsage usage) {
    struct Map {
        GpuBufferUsage bit;
        VkBufferUsageFlags flag;
    };
    static constexpr Map MAP[] = {
        {GpuBufferUsage::TransferSrc, VK_BUFFER_USAGE_TRANSFER_SRC_BIT},
        {GpuBufferUsage::TransferDst, VK_BUFFER_USAGE_TRANSFER_DST_BIT},
        {GpuBufferUsage::Vertex, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT},
        {GpuBufferUsage::Index, VK_BUFFER_USAGE_INDEX_BUFFER_BIT},
        {GpuBufferUsage::Uniform, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT},
        {GpuBufferUsage::Storage, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT},
        {GpuBufferUsage::Indirect, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT},
        {GpuBufferUsage::DeviceAddress, VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT},
        {GpuBufferUsage::AccelerationStructure, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR},
        {GpuBufferUsage::AccelerationInput, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR},
    };
    VkBufferUsageFlags flags = 0;
    for (const Map &entry : MAP) {
        if (hasUsage(usage, entry.bit)) {
            flags |= entry.flag;
        }
    }
    return flags;
}

VkImageUsageFlags toVk(GpuImageUsage usage) {
    struct Map {
        GpuImageUsage bit;
        VkImageUsageFlags flag;
    };
    static constexpr Map MAP[] = {
        {GpuImageUsage::TransferSrc, VK_IMAGE_USAGE_TRANSFER_SRC_BIT},
        {GpuImageUsage::TransferDst, VK_IMAGE_USAGE_TRANSFER_DST_BIT},
        {GpuImageUsage::Sampled, VK_IMAGE_USAGE_SAMPLED_BIT},
        {GpuImageUsage::Storage, VK_IMAGE_USAGE_STORAGE_BIT},
        {GpuImageUsage::ColorTarget, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT},
        {GpuImageUsage::DepthTarget, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT},
    };
    VkImageUsageFlags flags = 0;
    for (const Map &entry : MAP) {
        if (hasUsage(usage, entry.bit)) {
            flags |= entry.flag;
        }
    }
    return flags;
}

VkFormat toVk(GpuFormat format) { return gpuFormatToVk(format); }

bool validTag(GpuMemoryTag tag) {
    const int index = static_cast<int>(tag);
    return index >= 0 && index < GPU_MEMORY_TAG_COUNT;
}

std::string vkResultText(VkResult result) {
    switch (result) {
    case VK_ERROR_OUT_OF_DEVICE_MEMORY: return "out of video memory";
    case VK_ERROR_OUT_OF_HOST_MEMORY: return "out of system memory";
    default: return std::format("VkResult {}", static_cast<int>(result));
    }
}

} // namespace

const char *gpuMemoryTagName(GpuMemoryTag tag) { return validTag(tag) ? TAG_NAMES[static_cast<int>(tag)] : "invalid"; }

VkFormat gpuFormatToVk(GpuFormat format) {
    switch (format) {
    case GpuFormat::Rgba8Unorm: return VK_FORMAT_R8G8B8A8_UNORM;
    case GpuFormat::Rgba8Srgb: return VK_FORMAT_R8G8B8A8_SRGB;
    case GpuFormat::Bgra8Srgb: return VK_FORMAT_B8G8R8A8_SRGB;
    case GpuFormat::Rgba16Float: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case GpuFormat::Depth32Float: return VK_FORMAT_D32_SFLOAT;
    case GpuFormat::Bc1Unorm: return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
    case GpuFormat::Bc1Srgb: return VK_FORMAT_BC1_RGBA_SRGB_BLOCK;
    case GpuFormat::Bc3Unorm: return VK_FORMAT_BC3_UNORM_BLOCK;
    case GpuFormat::Bc3Srgb: return VK_FORMAT_BC3_SRGB_BLOCK;
    case GpuFormat::Bc4Unorm: return VK_FORMAT_BC4_UNORM_BLOCK;
    case GpuFormat::Bc5Unorm: return VK_FORMAT_BC5_UNORM_BLOCK;
    case GpuFormat::Bc6hUfloat: return VK_FORMAT_BC6H_UFLOAT_BLOCK;
    case GpuFormat::Bc7Unorm: return VK_FORMAT_BC7_UNORM_BLOCK;
    case GpuFormat::Bc7Srgb: return VK_FORMAT_BC7_SRGB_BLOCK;
    case GpuFormat::R8Unorm: return VK_FORMAT_R8_UNORM;
    case GpuFormat::R16Float: return VK_FORMAT_R16_SFLOAT;
    case GpuFormat::Rg16Float: return VK_FORMAT_R16G16_SFLOAT;
    case GpuFormat::R32Float: return VK_FORMAT_R32_SFLOAT;
    case GpuFormat::Rg32Float: return VK_FORMAT_R32G32_SFLOAT;
    case GpuFormat::Rgba32Float: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case GpuFormat::Rg11B10Float: return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    case GpuFormat::R32Uint: return VK_FORMAT_R32_UINT;
    }
    return VK_FORMAT_UNDEFINED;
}

bool gpuFormatIsCompressed(GpuFormat format) { return gpuFormatBlockWidth(format) == 4; }

uint32_t gpuFormatBlockWidth(GpuFormat format) {
    switch (format) {
    case GpuFormat::Bc1Unorm:
    case GpuFormat::Bc1Srgb:
    case GpuFormat::Bc3Unorm:
    case GpuFormat::Bc3Srgb:
    case GpuFormat::Bc4Unorm:
    case GpuFormat::Bc5Unorm:
    case GpuFormat::Bc6hUfloat:
    case GpuFormat::Bc7Unorm:
    case GpuFormat::Bc7Srgb: return 4;
    default: return 1;
    }
}

uint32_t gpuFormatBlockBytes(GpuFormat format) {
    switch (format) {
    case GpuFormat::Bc1Unorm:
    case GpuFormat::Bc1Srgb:
    case GpuFormat::Bc4Unorm: return 8;
    case GpuFormat::Bc3Unorm:
    case GpuFormat::Bc3Srgb:
    case GpuFormat::Bc5Unorm:
    case GpuFormat::Bc6hUfloat:
    case GpuFormat::Bc7Unorm:
    case GpuFormat::Bc7Srgb: return 16;
    default: return gpuFormatBytesPerPixel(format);
    }
}

uint64_t gpuImageLevelBytes(GpuFormat format, uint32_t width, uint32_t height) {
    if (width == 0 || height == 0) {
        return 0;
    }
    const uint64_t block = gpuFormatBlockWidth(format);
    return ((width + block - 1) / block) * ((height + block - 1) / block) * gpuFormatBlockBytes(format);
}

uint64_t gpuImageChainBytes(GpuFormat format, uint32_t width, uint32_t height, uint32_t levels) {
    uint64_t total = 0;
    for (uint32_t level = 0; level < levels; ++level) {
        total += gpuImageLevelBytes(format, std::max(width >> level, 1u), std::max(height >> level, 1u));
    }
    return total;
}

const char *gpuFormatName(GpuFormat format) {
    switch (format) {
    case GpuFormat::Rgba8Unorm: return "rgba8_unorm";
    case GpuFormat::Rgba8Srgb: return "rgba8_srgb";
    case GpuFormat::Bgra8Srgb: return "bgra8_srgb";
    case GpuFormat::Rgba16Float: return "rgba16_float";
    case GpuFormat::Depth32Float: return "depth32_float";
    case GpuFormat::Bc1Unorm: return "bc1_unorm";
    case GpuFormat::Bc1Srgb: return "bc1_srgb";
    case GpuFormat::Bc3Unorm: return "bc3_unorm";
    case GpuFormat::Bc3Srgb: return "bc3_srgb";
    case GpuFormat::Bc4Unorm: return "bc4_unorm";
    case GpuFormat::Bc5Unorm: return "bc5_unorm";
    case GpuFormat::Bc6hUfloat: return "bc6h_ufloat";
    case GpuFormat::Bc7Unorm: return "bc7_unorm";
    case GpuFormat::Bc7Srgb: return "bc7_srgb";
    case GpuFormat::R8Unorm: return "r8_unorm";
    case GpuFormat::R16Float: return "r16_float";
    case GpuFormat::Rg16Float: return "rg16_float";
    case GpuFormat::R32Float: return "r32_float";
    case GpuFormat::Rg32Float: return "rg32_float";
    case GpuFormat::Rgba32Float: return "rgba32_float";
    case GpuFormat::Rg11B10Float: return "rg11b10_float";
    case GpuFormat::R32Uint: return "r32_uint";
    }
    return "invalid";
}

uint32_t gpuFormatBytesPerPixel(GpuFormat format) {
    switch (format) {
    case GpuFormat::Rgba8Unorm:
    case GpuFormat::Rgba8Srgb:
    case GpuFormat::Bgra8Srgb:
    case GpuFormat::Depth32Float:
    case GpuFormat::R32Float:
    case GpuFormat::Rg16Float:
    case GpuFormat::Rg11B10Float: return 4;
    case GpuFormat::R32Uint: return 4;
    case GpuFormat::Rgba16Float:
    case GpuFormat::Rg32Float: return 8;
    case GpuFormat::Rgba32Float: return 16;
    case GpuFormat::R8Unorm: return 1;
    case GpuFormat::R16Float: return 2;
    default: return 0; // block-compressed
    }
}

int64_t gpuLeakedResources() { return g_leakedResources.load(std::memory_order_relaxed); }

void GpuDevice::Impl::setObjectName(VkObjectType type, uint64_t handle, const std::string &name) {
    if (!debugUtils) {
        return;
    }
    VkDebugUtilsObjectNameInfoEXT nameInfo{VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT};
    nameInfo.objectType = type;
    nameInfo.objectHandle = handle;
    nameInfo.pObjectName = name.c_str();
    vkSetDebugUtilsObjectNameEXT(device.device, &nameInfo);
}

void GpuDevice::Impl::releaseLeakedResources() {
    // The device is idle here, so freeing is safe; each resource is reported, counted, then freed.
    std::lock_guard lock(resourceMutex);
    std::vector<GpuBufferHandle> leakedBuffers;
    std::vector<GpuImageHandle> leakedImages;
    buffers.forEach([&](GpuBufferHandle handle, GpuBufferData &data) {
        STOK_LOG_ERROR(Gpu, "leaked buffer '{}' ({} bytes, tag {})", data.desc.name, data.bytes, gpuMemoryTagName(data.desc.tag));
        leakedBuffers.push_back(handle);
    });
    images.forEach([&](GpuImageHandle handle, GpuImageData &data) {
        STOK_LOG_ERROR(Gpu, "leaked image '{}' ({}x{} {}, {} bytes, tag {})", data.desc.name, data.desc.width,
                       data.desc.height, gpuFormatName(data.desc.format), data.bytes, gpuMemoryTagName(data.desc.tag));
        leakedImages.push_back(handle);
    });
    for (GpuBufferHandle handle : leakedBuffers) {
        g_leakedResources.fetch_add(1, std::memory_order_relaxed);
        const GpuBufferData *data = buffers.get(handle);
        vmaDestroyBuffer(allocator, data->buffer, data->allocation);
        buffers.destroy(handle);
    }
    for (GpuImageHandle handle : leakedImages) {
        g_leakedResources.fetch_add(1, std::memory_order_relaxed);
        const GpuImageData *data = images.get(handle);
        vmaDestroyImage(allocator, data->image, data->allocation);
        images.destroy(handle);
    }
    // Whatever VMA still holds now was not allocated through a handle: a bug in this module.
    VmaTotalStatistics total{};
    vmaCalculateStatistics(allocator, &total);
    if (total.total.statistics.allocationCount != 0) {
        STOK_LOG_ERROR(Gpu, "VMA still holds {} allocations ({} bytes) that no handle owns",
                       total.total.statistics.allocationCount, total.total.statistics.allocationBytes);
        g_leakedResources.fetch_add(total.total.statistics.allocationCount, std::memory_order_relaxed);
    }
}

GpuBufferHandle GpuDevice::createBuffer(const GpuBufferDesc &desc, std::string *error) {
    STOK_PROFILE_ZONE("GpuDevice createBuffer");
    auto fail = [&](std::string message) {
        message = std::format("cannot create buffer '{}': {}", desc.name, message);
        STOK_LOG_ERROR(Gpu, "{}", message);
        if (error != nullptr) {
            *error = std::move(message);
        }
        return GpuBufferHandle{};
    };
    if (desc.name.empty()) {
        return fail("every GPU resource needs a debug name");
    }
    if (desc.size == 0) {
        return fail("size is 0");
    }
    if (desc.usage == GpuBufferUsage::None) {
        return fail("no usage given");
    }
    if (!validTag(desc.tag)) {
        return fail("invalid memory tag");
    }

    VkBufferCreateInfo bufferInfo{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bufferInfo.size = desc.size;
    bufferInfo.usage = toVk(desc.usage);
    bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VmaAllocationCreateInfo allocationInfo{};
    allocationInfo.usage = VMA_MEMORY_USAGE_AUTO;
    switch (desc.location) {
    case GpuMemoryLocation::Device:
        allocationInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        break;
    case GpuMemoryLocation::Upload:
        allocationInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        break;
    case GpuMemoryLocation::Readback:
        allocationInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        break;
    }

    GpuBufferData data;
    data.desc = desc;
    VmaAllocationInfo resultInfo{};
    const VkResult result =
        vmaCreateBuffer(impl_->allocator, &bufferInfo, &allocationInfo, &data.buffer, &data.allocation, &resultInfo);
    if (result != VK_SUCCESS) {
        return fail(vkResultText(result));
    }
    data.bytes = resultInfo.size;
    data.mapped = resultInfo.pMappedData;
    if (hasUsage(desc.usage, GpuBufferUsage::DeviceAddress)) {
        VkBufferDeviceAddressInfo addressInfo{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
        addressInfo.buffer = data.buffer;
        data.address = vkGetBufferDeviceAddress(impl_->device.device, &addressInfo);
    }
    vmaSetAllocationName(impl_->allocator, data.allocation, desc.name.c_str());
    impl_->setObjectName(VK_OBJECT_TYPE_BUFFER, reinterpret_cast<uint64_t>(data.buffer), desc.name);

    std::lock_guard lock(impl_->resourceMutex);
    const int tag = static_cast<int>(desc.tag);
    impl_->live.bytes[tag] += static_cast<int64_t>(data.bytes);
    impl_->live.count[tag] += 1;
    impl_->live.liveBuffers += 1;
    return impl_->buffers.create(std::move(data));
}

GpuImageHandle GpuDevice::createImage(const GpuImageDesc &desc, std::string *error) {
    STOK_PROFILE_ZONE("GpuDevice createImage");
    auto fail = [&](std::string message) {
        message = std::format("cannot create image '{}': {}", desc.name, message);
        STOK_LOG_ERROR(Gpu, "{}", message);
        if (error != nullptr) {
            *error = std::move(message);
        }
        return GpuImageHandle{};
    };
    if (desc.name.empty()) {
        return fail("every GPU resource needs a debug name");
    }
    if (desc.width == 0 || desc.height == 0 || desc.mipLevels == 0) {
        return fail("width, height and mipLevels must be at least 1");
    }
    if (desc.mipLevels > static_cast<uint32_t>(std::bit_width(std::max(desc.width, desc.height)))) {
        return fail(std::format("{} mip levels do not fit {}x{}", desc.mipLevels, desc.width, desc.height));
    }
    if (desc.usage == GpuImageUsage::None) {
        return fail("no usage given");
    }
    if (!validTag(desc.tag)) {
        return fail("invalid memory tag");
    }
    if (desc.layers == 0 || desc.layers > 2048) {
        return fail(std::format("{} layers (1 to 2048 allowed)", desc.layers));
    }
    if (desc.cube && (desc.layers % 6 != 0 || desc.width != desc.height)) {
        return fail(std::format("a cube image needs 6 layers (or a multiple of 6 for a cube array) and a square size (got {} layers, {}x{})", desc.layers, desc.width, desc.height));
    }
    const VkFormat format = toVk(desc.format);
    if (format == VK_FORMAT_UNDEFINED) {
        return fail("invalid format");
    }
    if (gpuFormatIsCompressed(desc.format) && (desc.width % 4 != 0 || desc.height % 4 != 0)) {
        return fail(std::format("{} images need a width and height that are multiples of 4 (got {}x{})", gpuFormatName(desc.format),
                                desc.width, desc.height));
    }

    VkImageCreateInfo imageInfo{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    imageInfo.flags = (desc.mutableFormat ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0) | (desc.cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0);
    imageInfo.imageType = VK_IMAGE_TYPE_2D;
    imageInfo.format = format;
    imageInfo.extent = {desc.width, desc.height, 1};
    imageInfo.mipLevels = desc.mipLevels;
    imageInfo.arrayLayers = desc.layers;
    imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
    imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    imageInfo.usage = toVk(desc.usage);
    imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VmaAllocationCreateInfo allocationInfo{};
    allocationInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    if (hasUsage(desc.usage, GpuImageUsage::ColorTarget) || hasUsage(desc.usage, GpuImageUsage::DepthTarget)) {
        allocationInfo.flags = VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT; // render targets get their own block
    }

    GpuImageData data;
    data.desc = desc;
    VmaAllocationInfo resultInfo{};
    const VkResult result =
        vmaCreateImage(impl_->allocator, &imageInfo, &allocationInfo, &data.image, &data.allocation, &resultInfo);
    if (result != VK_SUCCESS) {
        return fail(vkResultText(result));
    }
    data.bytes = resultInfo.size;
    vmaSetAllocationName(impl_->allocator, data.allocation, desc.name.c_str());
    impl_->setObjectName(VK_OBJECT_TYPE_IMAGE, reinterpret_cast<uint64_t>(data.image), desc.name);

    std::lock_guard lock(impl_->resourceMutex);
    const int tag = static_cast<int>(desc.tag);
    impl_->live.bytes[tag] += static_cast<int64_t>(data.bytes);
    impl_->live.count[tag] += 1;
    impl_->live.liveImages += 1;
    return impl_->images.create(std::move(data));
}

bool GpuDevice::destroyBuffer(GpuBufferHandle handle) {
    STOK_PROFILE_ZONE("GpuDevice destroyBuffer");
    std::lock_guard lock(impl_->resourceMutex);
    const GpuBufferData *data = impl_->buffers.get(handle);
    if (data == nullptr) {
        return false;
    }
    // The caller guarantees the GPU is done with the buffer (Task 2.3's deletion queue does that for frames in flight).
    vmaDestroyBuffer(impl_->allocator, data->buffer, data->allocation);
    const int tag = static_cast<int>(data->desc.tag);
    impl_->live.bytes[tag] -= static_cast<int64_t>(data->bytes);
    impl_->live.count[tag] -= 1;
    impl_->live.liveBuffers -= 1;
    return impl_->buffers.destroy(handle);
}

bool GpuDevice::destroyImage(GpuImageHandle handle) {
    STOK_PROFILE_ZONE("GpuDevice destroyImage");
    std::lock_guard lock(impl_->resourceMutex);
    const GpuImageData *data = impl_->images.get(handle);
    if (data == nullptr) {
        return false;
    }
    vmaDestroyImage(impl_->allocator, data->image, data->allocation);
    const int tag = static_cast<int>(data->desc.tag);
    impl_->live.bytes[tag] -= static_cast<int64_t>(data->bytes);
    impl_->live.count[tag] -= 1;
    impl_->live.liveImages -= 1;
    return impl_->images.destroy(handle);
}

void *GpuDevice::mappedData(GpuBufferHandle handle) const {
    std::lock_guard lock(impl_->resourceMutex);
    const GpuBufferData *data = impl_->buffers.get(handle);
    return data != nullptr ? data->mapped : nullptr;
}

uint64_t GpuDevice::bufferBytes(GpuBufferHandle handle) const {
    std::lock_guard lock(impl_->resourceMutex);
    const GpuBufferData *data = impl_->buffers.get(handle);
    return data != nullptr ? data->bytes : 0;
}

uint64_t GpuDevice::imageBytes(GpuImageHandle handle) const {
    std::lock_guard lock(impl_->resourceMutex);
    const GpuImageData *data = impl_->images.get(handle);
    return data != nullptr ? data->bytes : 0;
}

GpuDevice::MemoryStats GpuDevice::memoryStats() const {
    MemoryStats stats;
    {
        std::lock_guard lock(impl_->resourceMutex);
        stats = impl_->live;
    }
    VmaTotalStatistics total{};
    vmaCalculateStatistics(impl_->allocator, &total);
    stats.vmaBlockBytes = static_cast<int64_t>(total.total.statistics.blockBytes);
    stats.vmaAllocationBytes = static_cast<int64_t>(total.total.statistics.allocationBytes);
    stats.vmaAllocations = total.total.statistics.allocationCount;
    return stats;
}

void GpuDevice::reportStats(FrameStats &stats) const {
    const MemoryStats memory = memoryStats();
    int64_t totalBytes = 0;
    for (int tag = 0; tag < GPU_MEMORY_TAG_COUNT; ++tag) {
        const std::string prefix = std::format("gpu.memory.{}", TAG_NAMES[tag]);
        stats.setCounter(prefix + ".bytes", memory.bytes[tag]);
        stats.setCounter(prefix + ".count", memory.count[tag]);
        totalBytes += memory.bytes[tag];
    }
    stats.setCounter("gpu.memory.total.bytes", totalBytes);
    stats.setCounter("gpu.memory.vma.blockBytes", memory.vmaBlockBytes);
    stats.setCounter("gpu.buffers", memory.liveBuffers);
    stats.setCounter("gpu.images", memory.liveImages);
    stats.setCounter("gpu.frames", framesSubmitted());
    // GPU time per pass (Task 2.12a), in microseconds: the newest finished frame and the average over all of them
    int64_t totalUs = 0;
    for (const GpuPassTime &pass : passTimes()) {
        stats.setCounter(std::format("gpu.pass.{}.us", pass.name), static_cast<int64_t>(pass.lastMs * 1000.0));
        stats.setCounter(std::format("gpu.pass.{}.avgUs", pass.name), static_cast<int64_t>(pass.averageMs * 1000.0));
        totalUs += static_cast<int64_t>(pass.lastMs * 1000.0);
    }
    stats.setCounter("gpu.pass.total.us", totalUs);
    stats.setCounter("gpu.timestamps", timestampsSupported() ? 1 : 0);
    stats.setCounter("gpu.deletions.pending", pendingDeletions());
    stats.setCounter("gpu.deletions.executed", executedDeletions());
    const GpuPipelineStats pipelines = pipelineStats();
    stats.setCounter("gpu.pipelines", pipelines.created);
    stats.setCounter("gpu.pipelines.cacheHits", pipelines.cacheHits);
    stats.setCounter("gpu.pipelines.createMs", static_cast<int64_t>(pipelines.createSeconds * 1000.0));
    stats.setCounter("gpu.shaderModules", pipelines.shaderModules);
    stats.setCounter("gpu.pipelineCache.bytes", pipelines.cacheBytes);
    const GpuUploadStats uploads = uploadStats();
    stats.setCounter("gpu.uploads", uploads.uploads);
    stats.setCounter("gpu.upload.bytes", uploads.bytes);
    stats.setCounter("gpu.upload.ms", static_cast<int64_t>(uploads.seconds * 1000.0));
    if (hasSwapchain()) {
        const GpuSwapchainInfo swapchain = swapchainInfo();
        stats.setCounter("gpu.swapchain.width", swapchain.width);
        stats.setCounter("gpu.swapchain.height", swapchain.height);
        stats.setCounter("gpu.swapchain.images", swapchain.imageCount);
        stats.setCounter("gpu.swapchain.acquired", swapchain.acquired);
        stats.setCounter("gpu.swapchain.presented", swapchain.presented);
        stats.setCounter("gpu.swapchain.recreations", swapchain.recreations);
        stats.setCounter("gpu.swapchain.outOfDate", swapchain.outOfDate);
        stats.setCounter("gpu.swapchain.suboptimal", swapchain.suboptimal);
        stats.setCounter("gpu.swapchain.skipped", swapchain.skipped);
        stats.setRunValue("gpu.presentMode", std::string(gpuPresentModeName(swapchain.mode)));
    }
}

} // namespace stok
