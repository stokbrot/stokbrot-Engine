#include "render/camera_fx.hpp"

#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/vfs.hpp"

#include <algorithm>
#include <format>

STOK_DECLARE_LOG_CATEGORY(Render)

namespace stok {

namespace {

constexpr uint32_t BINDINGS = 8; // depth, velocity, hdr, scratch, near, far, half colour, tiles
constexpr uint32_t TILE = 16;

bool failWith(std::string *error, const std::string &message) {
    if (error != nullptr) {
        *error = message;
    }
    return false;
}

void writeImage(VkDevice device, VkDescriptorSet set, uint32_t binding, VkDescriptorType type, VkImageView view, VkImageLayout layout) {
    VkDescriptorImageInfo info{VK_NULL_HANDLE, view, layout};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = set;
    write.dstBinding = binding;
    write.descriptorCount = 1;
    write.descriptorType = type;
    write.pImageInfo = &info;
    vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
}

void between(VkCommandBuffer commands) { // the next dispatch reads (or overwrites) what this one wrote
    VkMemoryBarrier2 memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    memory.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    memory.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    memory.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    memory.dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.memoryBarrierCount = 1;
    dependency.pMemoryBarriers = &memory;
    vkCmdPipelineBarrier2(commands, &dependency);
}

} // namespace

bool CameraFx::create(GpuDevice &device, Vfs &vfs, std::string *error) {
    STOK_PROFILE_ZONE("create camera fx");
    device_ = &device;
    GpuDevice::Impl &gpu = gpuInternal(device);
    VkDevice vk = gpu.device.device;
    std::string readError;
    const std::optional<std::vector<uint8_t>> spirv = vfs.readFile("engine://shaders/camera_fx.spv", &readError);
    if (!spirv) {
        device_ = nullptr;
        return failWith(error, std::format("cannot load shader engine://shaders/camera_fx.spv: {}", readError));
    }
    std::string message;
    module_ = gpu.createShaderModule(spirv->data(), spirv->size(), "camera_fx.spv", message);
    if (module_ == VK_NULL_HANDLE) {
        device_ = nullptr;
        return failWith(error, message);
    }
    VkDescriptorSetLayoutBinding bindings[BINDINGS]{};
    for (uint32_t i = 0; i < BINDINGS; ++i) {
        bindings[i].binding = i;
        bindings[i].descriptorType = i < 2 ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    VkDescriptorSetLayoutCreateInfo setInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    setInfo.bindingCount = BINDINGS;
    setInfo.pBindings = bindings;
    bool ok = vkCreateDescriptorSetLayout(vk, &setInfo, nullptr, &setLayout_) == VK_SUCCESS;
    const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Push)};
    VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layoutInfo.setLayoutCount = 1;
    layoutInfo.pSetLayouts = &setLayout_;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &range;
    ok = ok && vkCreatePipelineLayout(vk, &layoutInfo, nullptr, &layout_) == VK_SUCCESS;
    const VkDescriptorPoolSize poolSizes[] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 2}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, BINDINGS - 2}};
    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.maxSets = 1;
    poolInfo.poolSizeCount = 2;
    poolInfo.pPoolSizes = poolSizes;
    ok = ok && vkCreateDescriptorPool(vk, &poolInfo, nullptr, &pool_) == VK_SUCCESS;
    if (ok) {
        VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        allocate.descriptorPool = pool_;
        allocate.descriptorSetCount = 1;
        allocate.pSetLayouts = &setLayout_;
        ok = vkAllocateDescriptorSets(vk, &allocate, &set_) == VK_SUCCESS;
    }
    if (!ok) {
        destroy();
        return failWith(error, "cannot create the camera fx descriptors");
    }
    gpu.setObjectName(VK_OBJECT_TYPE_DESCRIPTOR_SET, reinterpret_cast<uint64_t>(set_), "camera_fx.set");
    downPipeline_ = gpu.createComputePipeline(layout_, module_, "csDown", "pipeline.dof_down", message);
    gatherPipeline_ = gpu.createComputePipeline(layout_, module_, "csGather", "pipeline.dof_gather", message);
    compositePipeline_ = gpu.createComputePipeline(layout_, module_, "csComposite", "pipeline.dof_composite", message);
    tilePipeline_ = gpu.createComputePipeline(layout_, module_, "csTileMax", "pipeline.motion_blur_tiles", message);
    copyPipeline_ = gpu.createComputePipeline(layout_, module_, "csCopy", "pipeline.motion_blur_copy", message);
    blurPipeline_ = gpu.createComputePipeline(layout_, module_, "csBlur", "pipeline.motion_blur", message);
    if (downPipeline_ == VK_NULL_HANDLE || gatherPipeline_ == VK_NULL_HANDLE || compositePipeline_ == VK_NULL_HANDLE ||
        tilePipeline_ == VK_NULL_HANDLE || copyPipeline_ == VK_NULL_HANDLE || blurPipeline_ == VK_NULL_HANDLE) {
        destroy();
        return failWith(error, message.empty() ? "cannot create the camera fx pipelines" : message);
    }
    return true;
}

void CameraFx::destroySizeDependent() {
    if (device_ == nullptr) {
        return;
    }
    VkDevice vk = gpuInternal(*device_).device.device;
    for (uint32_t i = 0; i < IMAGES; ++i) {
        if (views_[i] != VK_NULL_HANDLE) {
            vkDestroyImageView(vk, views_[i], nullptr);
            views_[i] = VK_NULL_HANDLE;
        }
        if (!handles_[i].isNull()) {
            device_->destroyImage(handles_[i]);
            handles_[i] = {};
        }
        images_[i] = VK_NULL_HANDLE;
    }
    bytes_ = 0;
    width_ = height_ = 0;
}

void CameraFx::destroy() {
    if (device_ == nullptr) {
        return;
    }
    destroySizeDependent();
    VkDevice vk = gpuInternal(*device_).device.device;
    for (VkPipeline *pipeline : {&downPipeline_, &gatherPipeline_, &compositePipeline_, &tilePipeline_, &copyPipeline_, &blurPipeline_}) {
        if (*pipeline != VK_NULL_HANDLE) {
            vkDestroyPipeline(vk, *pipeline, nullptr);
            *pipeline = VK_NULL_HANDLE;
        }
    }
    if (pool_ != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(vk, pool_, nullptr);
        pool_ = VK_NULL_HANDLE;
        set_ = VK_NULL_HANDLE;
    }
    if (layout_ != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(vk, layout_, nullptr);
        layout_ = VK_NULL_HANDLE;
    }
    if (setLayout_ != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(vk, setLayout_, nullptr);
        setLayout_ = VK_NULL_HANDLE;
    }
    if (module_ != VK_NULL_HANDLE) {
        vkDestroyShaderModule(vk, module_, nullptr);
        module_ = VK_NULL_HANDLE;
    }
    device_ = nullptr;
}

bool CameraFx::resize(uint32_t width, uint32_t height, VkImageView depthView, VkImageView velocityView, VkImageView hdrView, std::string *error) {
    STOK_PROFILE_ZONE("resize camera fx");
    device_->waitIdle(); // the old images and the set may still be in use by a frame in flight
    destroySizeDependent();
    GpuDevice::Impl &gpu = gpuInternal(*device_);
    const uint32_t halfWidth = std::max((width + 1) / 2, 1u);
    const uint32_t halfHeight = std::max((height + 1) / 2, 1u);
    const uint32_t tilesWidth = (width + TILE - 1) / TILE;
    const uint32_t tilesHeight = (height + TILE - 1) / TILE;
    struct Spec {
        uint32_t w, h;
        GpuFormat format;
        const char *name;
    };
    const Spec specs[IMAGES] = {{width, height, GpuFormat::Rgba16Float, "renderer.fx_scratch"},
                                {halfWidth, halfHeight, GpuFormat::Rgba16Float, "renderer.fx_near"},
                                {halfWidth, halfHeight, GpuFormat::Rgba16Float, "renderer.fx_far"},
                                {halfWidth, halfHeight, GpuFormat::Rgba16Float, "renderer.fx_half"},
                                {tilesWidth, tilesHeight, GpuFormat::Rg16Float, "renderer.fx_tiles"}};
    for (uint32_t i = 0; i < IMAGES; ++i) {
        GpuImageDesc desc;
        desc.width = specs[i].w;
        desc.height = specs[i].h;
        desc.format = specs[i].format;
        desc.usage = GpuImageUsage::Storage;
        desc.tag = GpuMemoryTag::RenderTarget;
        desc.name = specs[i].name;
        handles_[i] = device_->createImage(desc, error);
        if (handles_[i].isNull()) {
            destroySizeDependent();
            return false;
        }
        {
            std::lock_guard lock(gpu.resourceMutex);
            images_[i] = gpu.images.get(handles_[i])->image;
        }
        GpuImageViewDesc viewDesc;
        viewDesc.name = "camera_fx.view";
        std::string message;
        views_[i] = gpu.createImageView(handles_[i], viewDesc, message);
        if (views_[i] == VK_NULL_HANDLE) {
            destroySizeDependent();
            return failWith(error, message);
        }
        bytes_ += gpuImageLevelBytes(specs[i].format, specs[i].w, specs[i].h);
    }
    width_ = width;
    height_ = height;
    VkDevice vk = gpu.device.device;
    writeImage(vk, set_, 0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, depthView, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
    writeImage(vk, set_, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, velocityView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    writeImage(vk, set_, 2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, hdrView, VK_IMAGE_LAYOUT_GENERAL);
    for (uint32_t i = 0; i < IMAGES; ++i) {
        writeImage(vk, set_, 3 + i, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, views_[i], VK_IMAGE_LAYOUT_GENERAL);
    }
    STOK_LOG_INFO(Render, "camera fx: {}x{}, {:.2f} MiB", width, height, static_cast<double>(bytes_) / (1024.0 * 1024.0));
    return true;
}

void CameraFx::begin(VkCommandBuffer commands, const Push &push, const uint32_t *images, uint32_t imageCount) {
    // the private images are rewritten completely: drop the old contents; the barrier also orders this frame's writes after last frame's reads
    VkImageMemoryBarrier2 barriers[IMAGES]{};
    for (uint32_t i = 0; i < imageCount; ++i) {
        barriers[i].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
        barriers[i].srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        barriers[i].srcAccessMask = VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT;
        barriers[i].dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        barriers[i].dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
        barriers[i].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        barriers[i].newLayout = VK_IMAGE_LAYOUT_GENERAL;
        barriers[i].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barriers[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barriers[i].image = images_[images[i]];
        barriers[i].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    }
    VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.imageMemoryBarrierCount = imageCount;
    dependency.pImageMemoryBarriers = barriers;
    vkCmdPipelineBarrier2(commands, &dependency);
    vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &set_, 0, nullptr);
    Push full = push;
    full.width = width_;
    full.height = height_;
    full.halfWidth = std::max((width_ + 1) / 2, 1u);
    full.halfHeight = std::max((height_ + 1) / 2, 1u);
    full.tilesWidth = (width_ + TILE - 1) / TILE;
    full.tilesHeight = (height_ + TILE - 1) / TILE;
    vkCmdPushConstants(commands, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(full), &full);
}

void CameraFx::recordDof(VkCommandBuffer commands, const Push &push) {
    STOK_PROFILE_ZONE("depth of field");
    const uint32_t images[3] = {1, 2, 3};
    begin(commands, push, images, 3);
    const uint32_t halfWidth = std::max((width_ + 1) / 2, 1u);
    const uint32_t halfHeight = std::max((height_ + 1) / 2, 1u);
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, downPipeline_);
    vkCmdDispatch(commands, (halfWidth + 7) / 8, (halfHeight + 7) / 8, 1);
    between(commands);
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, gatherPipeline_);
    vkCmdDispatch(commands, (halfWidth + 7) / 8, (halfHeight + 7) / 8, 1);
    between(commands);
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, compositePipeline_);
    vkCmdDispatch(commands, (width_ + 7) / 8, (height_ + 7) / 8, 1);
}

void CameraFx::recordMotionBlur(VkCommandBuffer commands, const Push &push) {
    STOK_PROFILE_ZONE("motion blur");
    const uint32_t images[2] = {0, 4};
    begin(commands, push, images, 2);
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, tilePipeline_);
    vkCmdDispatch(commands, (width_ + TILE - 1) / TILE, (height_ + TILE - 1) / TILE, 1);
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, copyPipeline_);
    vkCmdDispatch(commands, (width_ + 7) / 8, (height_ + 7) / 8, 1);
    between(commands);
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, blurPipeline_);
    vkCmdDispatch(commands, (width_ + 7) / 8, (height_ + 7) / 8, 1);
}

} // namespace stok
