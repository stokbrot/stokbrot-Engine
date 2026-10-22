// Compute pipelines, image views of mip and layer ranges and samplers (Task 5.4a): the GPU-layer pieces the shadow, IBL and post passes of
// Phase 5 are built from. Internal like the rest of gpu_device_impl.hpp; the real-GPU tests reach them through stok/gpu/gpu_probe.hpp.
#include "stok/gpu/gpu_device.hpp"
#include "gpu/gpu_device_impl.hpp"

#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"

#include <algorithm>
#include <chrono>
#include <format>

STOK_DECLARE_LOG_CATEGORY(Gpu)

namespace stok {

VkPipeline GpuDevice::Impl::createComputePipeline(VkPipelineLayout layout, VkShaderModule module, const char *entry, const std::string &name,
                                                  std::string &error) {
    STOK_PROFILE_ZONE("create compute pipeline");
    if (layout == VK_NULL_HANDLE || module == VK_NULL_HANDLE) {
        error = std::format("compute pipeline '{}' needs a layout and a shader module", name);
        return VK_NULL_HANDLE;
    }
    VkComputePipelineCreateInfo createInfo{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    createInfo.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    createInfo.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    createInfo.stage.module = module;
    createInfo.stage.pName = entry;
    createInfo.layout = layout;
    VkPipelineCache cache = VK_NULL_HANDLE;
    {
        std::lock_guard lock(pipelineMutex);
        cache = pipelineCache;
    }
    VkPipeline pipeline = VK_NULL_HANDLE;
    const auto start = std::chrono::steady_clock::now();
    const VkResult result = vkCreateComputePipelines(device.device, cache, 1, &createInfo, nullptr, &pipeline);
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    if (result != VK_SUCCESS) {
        error = std::format("cannot create compute pipeline '{}' (VkResult {})", name, static_cast<int>(result));
        return VK_NULL_HANDLE;
    }
    setObjectName(VK_OBJECT_TYPE_PIPELINE, reinterpret_cast<uint64_t>(pipeline), name);
    {
        std::lock_guard lock(pipelineMutex);
        ++pipelineStats.created;
        pipelineStats.createSeconds += seconds;
    }
    STOK_LOG_INFO(Gpu, "compute pipeline '{}' created in {:.2f} ms", name, seconds * 1000.0);
    return pipeline;
}

VkImageView GpuDevice::Impl::createImageView(GpuImageHandle image, const GpuImageViewDesc &desc, std::string &error) {
    STOK_PROFILE_ZONE("create image view");
    GpuImageDesc imageDesc;
    VkImage vkImage = VK_NULL_HANDLE;
    {
        std::lock_guard lock(resourceMutex);
        const GpuImageData *data = images.get(image);
        if (data == nullptr) {
            error = std::format("view '{}': the image handle is null or stale", desc.name);
            return VK_NULL_HANDLE;
        }
        imageDesc = data->desc;
        vkImage = data->image;
    }
    const GpuFormat format = desc.useImageFormat ? imageDesc.format : desc.format;
    if (desc.mipCount == 0 || desc.baseMip + desc.mipCount > imageDesc.mipLevels) {
        error = std::format("view '{}': mips {}..{} are outside the {} levels of '{}'", desc.name, desc.baseMip, desc.baseMip + desc.mipCount,
                            imageDesc.mipLevels, imageDesc.name);
        return VK_NULL_HANDLE;
    }
    if (desc.layerCount == 0 || desc.baseLayer + desc.layerCount > imageDesc.layers) {
        error = std::format("view '{}': layers {}..{} are outside the {} layers of '{}'", desc.name, desc.baseLayer,
                            desc.baseLayer + desc.layerCount, imageDesc.layers, imageDesc.name);
        return VK_NULL_HANDLE;
    }
    if (format != imageDesc.format && !imageDesc.mutableFormat) {
        error = std::format("view '{}': '{}' is {} and was not created mutableFormat, so it cannot be seen as {}", desc.name, imageDesc.name,
                            gpuFormatName(imageDesc.format), gpuFormatName(format));
        return VK_NULL_HANDLE;
    }
    VkImageViewType type = VK_IMAGE_VIEW_TYPE_2D;
    switch (desc.kind) {
    case GpuViewKind::Image2D:
        if (desc.layerCount != 1) {
            error = std::format("view '{}': a 2D view shows one layer (got {})", desc.name, desc.layerCount);
            return VK_NULL_HANDLE;
        }
        type = VK_IMAGE_VIEW_TYPE_2D;
        break;
    case GpuViewKind::Image2DArray: type = VK_IMAGE_VIEW_TYPE_2D_ARRAY; break;
    case GpuViewKind::Cube:
    case GpuViewKind::CubeArray:
        if (!imageDesc.cube) {
            error = std::format("view '{}': '{}' was not created as a cube image", desc.name, imageDesc.name);
            return VK_NULL_HANDLE;
        }
        if (desc.layerCount % 6 != 0 || (desc.kind == GpuViewKind::Cube && desc.layerCount != 6)) {
            error = std::format("view '{}': a cube view shows 6 layers (a cube array a multiple of 6), got {}", desc.name, desc.layerCount);
            return VK_NULL_HANDLE;
        }
        type = desc.kind == GpuViewKind::Cube ? VK_IMAGE_VIEW_TYPE_CUBE : VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
        break;
    }
    VkImageViewCreateInfo createInfo{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    createInfo.image = vkImage;
    createInfo.viewType = type;
    createInfo.format = gpuFormatToVk(format);
    createInfo.subresourceRange.aspectMask = format == GpuFormat::Depth32Float ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    createInfo.subresourceRange.baseMipLevel = desc.baseMip;
    createInfo.subresourceRange.levelCount = desc.mipCount;
    createInfo.subresourceRange.baseArrayLayer = desc.baseLayer;
    createInfo.subresourceRange.layerCount = desc.layerCount;
    VkImageView view = VK_NULL_HANDLE;
    if (const VkResult result = vkCreateImageView(device.device, &createInfo, nullptr, &view); result != VK_SUCCESS) {
        error = std::format("cannot create view '{}' (VkResult {})", desc.name, static_cast<int>(result));
        return VK_NULL_HANDLE;
    }
    setObjectName(VK_OBJECT_TYPE_IMAGE_VIEW, reinterpret_cast<uint64_t>(view), desc.name);
    return view;
}

VkSampler GpuDevice::Impl::createSampler(const GpuSamplerDesc &desc, std::string &error) {
    STOK_PROFILE_ZONE("create sampler");
    const float deviceMax = device.physical_device.properties.limits.maxSamplerAnisotropy;
    VkSamplerCreateInfo createInfo{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    createInfo.magFilter = desc.filter;
    createInfo.minFilter = desc.filter;
    createInfo.mipmapMode = desc.mipmap;
    createInfo.addressModeU = createInfo.addressModeV = createInfo.addressModeW = desc.address;
    createInfo.anisotropyEnable = desc.maxAnisotropy > 1.0f ? VK_TRUE : VK_FALSE;
    createInfo.maxAnisotropy = std::min(std::max(desc.maxAnisotropy, 1.0f), deviceMax);
    createInfo.compareEnable = desc.compare ? VK_TRUE : VK_FALSE;
    createInfo.compareOp = desc.compare ? desc.compareOp : VK_COMPARE_OP_ALWAYS;
    createInfo.minLod = 0.0f;
    createInfo.maxLod = VK_LOD_CLAMP_NONE;
    createInfo.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE; // outside a shadow map nothing is in shadow
    VkSampler sampler = VK_NULL_HANDLE;
    if (const VkResult result = vkCreateSampler(device.device, &createInfo, nullptr, &sampler); result != VK_SUCCESS) {
        error = std::format("cannot create sampler '{}' (VkResult {})", desc.name, static_cast<int>(result));
        return VK_NULL_HANDLE;
    }
    setObjectName(VK_OBJECT_TYPE_SAMPLER, reinterpret_cast<uint64_t>(sampler), desc.name);
    return sampler;
}

} // namespace stok
