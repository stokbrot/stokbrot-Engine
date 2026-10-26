#include "render/hiz.hpp"

#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/vfs.hpp"

#include <algorithm>
#include <bit>
#include <format>

STOK_DECLARE_LOG_CATEGORY(Render)

namespace stok {

namespace {

struct HizPush { // shaders/hiz.slang
    uint32_t srcWidth, srcHeight, dstWidth, dstHeight;
};

bool failWith(std::string *error, const std::string &message) {
    if (error != nullptr) {
        *error = message;
    }
    return false;
}

} // namespace

bool Hiz::create(GpuDevice &device, Vfs &vfs, std::string *error, bool maxReduction) {
    STOK_PROFILE_ZONE("create hiz");
    device_ = &device;
    GpuDevice::Impl &gpu = gpuInternal(device);
    VkDevice vk = gpu.device.device;
    std::string readError;
    const std::optional<std::vector<uint8_t>> spirv = vfs.readFile("engine://shaders/hiz.spv", &readError);
    if (!spirv) {
        device_ = nullptr;
        return failWith(error, std::format("cannot load shader engine://shaders/hiz.spv: {}", readError));
    }
    std::string message;
    module_ = gpu.createShaderModule(spirv->data(), spirv->size(), "hiz.spv", message);
    if (module_ == VK_NULL_HANDLE) {
        device_ = nullptr;
        return failWith(error, message);
    }
    const VkDescriptorType types[3] = {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE};
    VkDescriptorSetLayoutBinding bindings[3]{};
    VkDescriptorBindingFlags bindingFlags[3];
    for (uint32_t i = 0; i < 3; ++i) {
        bindings[i].binding = i;
        bindings[i].descriptorType = types[i];
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        bindingFlags[i] = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT; // level 0 reads the depth (0), the others the level below (2)
    }
    VkDescriptorSetLayoutBindingFlagsCreateInfo flags{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
    flags.bindingCount = 3;
    flags.pBindingFlags = bindingFlags;
    VkDescriptorSetLayoutCreateInfo setInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    setInfo.pNext = &flags;
    setInfo.bindingCount = 3;
    setInfo.pBindings = bindings;
    bool ok = vkCreateDescriptorSetLayout(vk, &setInfo, nullptr, &setLayout_) == VK_SUCCESS;
    const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(HizPush)};
    VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layoutInfo.setLayoutCount = 1;
    layoutInfo.pSetLayouts = &setLayout_;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &range;
    ok = ok && vkCreatePipelineLayout(vk, &layoutInfo, nullptr, &layout_) == VK_SUCCESS;
    const VkDescriptorPoolSize poolSizes[] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, MAX_LEVELS}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2 * MAX_LEVELS}};
    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.maxSets = MAX_LEVELS;
    poolInfo.poolSizeCount = 2;
    poolInfo.pPoolSizes = poolSizes;
    ok = ok && vkCreateDescriptorPool(vk, &poolInfo, nullptr, &pool_) == VK_SUCCESS;
    for (uint32_t i = 0; ok && i < MAX_LEVELS; ++i) {
        VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        allocate.descriptorPool = pool_;
        allocate.descriptorSetCount = 1;
        allocate.pSetLayouts = &setLayout_;
        ok = vkAllocateDescriptorSets(vk, &allocate, &sets_[i]) == VK_SUCCESS;
        if (ok) {
            gpu.setObjectName(VK_OBJECT_TYPE_DESCRIPTOR_SET, reinterpret_cast<uint64_t>(sets_[i]), "hiz.set");
        }
    }
    if (!ok) {
        destroy();
        return failWith(error, "cannot create the depth pyramid descriptors");
    }
    copyPipeline_ = gpu.createComputePipeline(layout_, module_, "csHizCopy", "pipeline.hiz_copy", message);
    downPipeline_ = gpu.createComputePipeline(layout_, module_, maxReduction ? "csHizDownMax" : "csHizDown",
                                              maxReduction ? "pipeline.hiz_down_max" : "pipeline.hiz_down", message);
    if (copyPipeline_ == VK_NULL_HANDLE || downPipeline_ == VK_NULL_HANDLE) {
        destroy();
        return failWith(error, message.empty() ? "cannot create the depth pyramid pipelines" : message);
    }
    return true;
}

void Hiz::destroySizeDependent() {
    if (device_ == nullptr) {
        return;
    }
    VkDevice vk = gpuInternal(*device_).device.device;
    for (VkImageView &view : levelViews_) {
        if (view != VK_NULL_HANDLE) {
            vkDestroyImageView(vk, view, nullptr);
            view = VK_NULL_HANDLE;
        }
    }
    if (sampledView_ != VK_NULL_HANDLE) {
        vkDestroyImageView(vk, sampledView_, nullptr);
        sampledView_ = VK_NULL_HANDLE;
    }
    if (!pyramid_.isNull()) {
        device_->destroyImage(pyramid_);
        pyramid_ = {};
    }
    pyramidImage_ = VK_NULL_HANDLE;
    bytes_ = 0;
    width_ = height_ = levels_ = 0;
}

void Hiz::destroy() {
    if (device_ == nullptr) {
        return;
    }
    destroySizeDependent();
    VkDevice vk = gpuInternal(*device_).device.device;
    for (const VkPipeline pipeline : {copyPipeline_, downPipeline_}) {
        if (pipeline != VK_NULL_HANDLE) {
            vkDestroyPipeline(vk, pipeline, nullptr);
        }
    }
    copyPipeline_ = downPipeline_ = VK_NULL_HANDLE;
    if (pool_ != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(vk, pool_, nullptr);
        pool_ = VK_NULL_HANDLE;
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

void Hiz::writeImage(VkDescriptorSet set, uint32_t binding, VkDescriptorType type, VkImageView view, VkImageLayout layout) {
    VkDescriptorImageInfo info{VK_NULL_HANDLE, view, layout};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = set;
    write.dstBinding = binding;
    write.descriptorCount = 1;
    write.descriptorType = type;
    write.pImageInfo = &info;
    vkUpdateDescriptorSets(gpuInternal(*device_).device.device, 1, &write, 0, nullptr);
}

bool Hiz::resize(uint32_t width, uint32_t height, VkImageView depthView, std::string *error) {
    STOK_PROFILE_ZONE("resize hiz");
    device_->waitIdle(); // the old image and the sets may still be in use by a frame in flight
    destroySizeDependent();
    GpuDevice::Impl &gpu = gpuInternal(*device_);
    width_ = width;
    height_ = height;
    levels_ = std::clamp(static_cast<uint32_t>(std::bit_width(std::max(width, height))), 1u, MAX_LEVELS);
    GpuImageDesc desc;
    desc.width = width;
    desc.height = height;
    desc.mipLevels = levels_;
    desc.format = GpuFormat::R32Float;
    desc.usage = GpuImageUsage::Storage | GpuImageUsage::Sampled;
    desc.tag = GpuMemoryTag::RenderTarget;
    desc.name = "renderer.hiz";
    pyramid_ = device_->createImage(desc, error);
    if (pyramid_.isNull()) {
        width_ = height_ = levels_ = 0;
        return false;
    }
    {
        std::lock_guard lock(gpu.resourceMutex);
        pyramidImage_ = gpu.images.get(pyramid_)->image;
    }
    for (uint32_t i = 0; i < levels_; ++i) {
        bytes_ += gpuImageLevelBytes(GpuFormat::R32Float, std::max(width >> i, 1u), std::max(height >> i, 1u));
    }
    std::string message;
    bool viewsOk = true;
    for (uint32_t i = 0; i < levels_ && viewsOk; ++i) {
        GpuImageViewDesc view;
        view.baseMip = i;
        view.name = "hiz.level.view";
        levelViews_[i] = gpu.createImageView(pyramid_, view, message);
        viewsOk = levelViews_[i] != VK_NULL_HANDLE;
    }
    if (viewsOk) {
        GpuImageViewDesc view;
        view.mipCount = levels_;
        view.name = "hiz.sampled.view";
        sampledView_ = gpu.createImageView(pyramid_, view, message);
        viewsOk = sampledView_ != VK_NULL_HANDLE;
    }
    if (!viewsOk) {
        destroySizeDependent();
        return failWith(error, message);
    }
    constexpr VkDescriptorType STORAGE = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    writeImage(sets_[0], 0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, depthView, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
    writeImage(sets_[0], 1, STORAGE, levelViews_[0], VK_IMAGE_LAYOUT_GENERAL);
    for (uint32_t i = 1; i < levels_; ++i) {
        writeImage(sets_[i], 2, STORAGE, levelViews_[i - 1], VK_IMAGE_LAYOUT_GENERAL);
        writeImage(sets_[i], 1, STORAGE, levelViews_[i], VK_IMAGE_LAYOUT_GENERAL);
    }
    STOK_LOG_INFO(Render, "depth pyramid: {}x{} ({} levels), {:.2f} MiB", width_, height_, levels_, static_cast<double>(bytes_) / (1024.0 * 1024.0));
    return true;
}

void Hiz::record(VkCommandBuffer commands, bool forFragment) {
    const VkPipelineStageFlags2 fragment = forFragment ? VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT : 0;
    STOK_PROFILE_ZONE("hiz build");
    {
        // every level is rewritten, so the old contents are dropped (UNDEFINED); the barrier also orders this frame's writes after the last
        // frame's reads of the pyramid by the culling shader
        VkImageMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        barrier.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | fragment;
        barrier.srcAccessMask = VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT;
        barrier.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        barrier.dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
        barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = pyramidImage_;
        barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, 1};
        VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dependency.imageMemoryBarrierCount = 1;
        dependency.pImageMemoryBarriers = &barrier;
        vkCmdPipelineBarrier2(commands, &dependency);
    }
    for (uint32_t level = 0; level < levels_; ++level) {
        const uint32_t dstWidth = std::max(width_ >> level, 1u);
        const uint32_t dstHeight = std::max(height_ >> level, 1u);
        const HizPush push{level == 0 ? width_ : std::max(width_ >> (level - 1), 1u), level == 0 ? height_ : std::max(height_ >> (level - 1), 1u), dstWidth,
                           dstHeight};
        vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, level == 0 ? copyPipeline_ : downPipeline_);
        vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &sets_[level], 0, nullptr);
        vkCmdPushConstants(commands, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
        vkCmdDispatch(commands, (dstWidth + 7) / 8, (dstHeight + 7) / 8, 1);
        VkMemoryBarrier2 memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        memory.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        memory.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
        memory.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | fragment;
        memory.dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT; // the last level goes on to the culling shader (sampled)
        VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dependency.memoryBarrierCount = 1;
        dependency.pMemoryBarriers = &memory;
        vkCmdPipelineBarrier2(commands, &dependency);
    }
}

} // namespace stok
