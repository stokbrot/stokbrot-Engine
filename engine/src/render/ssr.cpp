#include "render/ssr.hpp"

#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/vfs.hpp"

#include <algorithm>
#include <bit>
#include <format>

STOK_DEFINE_LOG_CATEGORY(SsrLog, "ssr")

namespace stok {

namespace {

struct SsrPush { // shaders/ssr.slang
    uint32_t srcWidth, srcHeight, dstWidth, dstHeight;
    float scale;
    uint32_t pad[3];
};

bool failWith(std::string *error, const std::string &message) {
    if (error != nullptr) {
        *error = message;
    }
    return false;
}

constexpr uint32_t BINDINGS = 3;
constexpr VkDescriptorType TYPES[BINDINGS] = {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE};

} // namespace

bool Ssr::create(GpuDevice &device, Vfs &vfs, std::string *error) {
    STOK_PROFILE_ZONE("create ssr");
    if (!hiz_.create(device, vfs, error, true)) {
        return false;
    }
    device_ = &device;
    GpuDevice::Impl &gpu = gpuInternal(device);
    VkDevice vk = gpu.device.device;
    std::string readError;
    const std::optional<std::vector<uint8_t>> spirv = vfs.readFile("engine://shaders/ssr.spv", &readError);
    if (!spirv) {
        destroy();
        return failWith(error, std::format("cannot load shader engine://shaders/ssr.spv: {}", readError));
    }
    std::string message;
    module_ = gpu.createShaderModule(spirv->data(), spirv->size(), "ssr.spv", message);
    if (module_ == VK_NULL_HANDLE) {
        destroy();
        return failWith(error, message);
    }
    VkDescriptorSetLayoutBinding bindings[BINDINGS]{};
    VkDescriptorBindingFlags bindingFlags[BINDINGS];
    for (uint32_t i = 0; i < BINDINGS; ++i) {
        bindings[i].binding = i;
        bindings[i].descriptorType = TYPES[i];
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        bindingFlags[i] = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT; // level 0 reads the scene target (0), the others the level below (2)
    }
    VkDescriptorSetLayoutBindingFlagsCreateInfo flags{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
    flags.bindingCount = BINDINGS;
    flags.pBindingFlags = bindingFlags;
    VkDescriptorSetLayoutCreateInfo setInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    setInfo.pNext = &flags;
    setInfo.bindingCount = BINDINGS;
    setInfo.pBindings = bindings;
    bool ok = vkCreateDescriptorSetLayout(vk, &setInfo, nullptr, &setLayout_) == VK_SUCCESS;
    const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(SsrPush)};
    VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layoutInfo.setLayoutCount = 1;
    layoutInfo.pSetLayouts = &setLayout_;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &range;
    ok = ok && vkCreatePipelineLayout(vk, &layoutInfo, nullptr, &layout_) == VK_SUCCESS;
    const VkDescriptorPoolSize poolSizes[] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, MAX_HISTORY_LEVELS}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2 * MAX_HISTORY_LEVELS}};
    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.maxSets = MAX_HISTORY_LEVELS;
    poolInfo.poolSizeCount = 2;
    poolInfo.pPoolSizes = poolSizes;
    ok = ok && vkCreateDescriptorPool(vk, &poolInfo, nullptr, &pool_) == VK_SUCCESS;
    for (uint32_t i = 0; ok && i < MAX_HISTORY_LEVELS; ++i) {
        VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        allocate.descriptorPool = pool_;
        allocate.descriptorSetCount = 1;
        allocate.pSetLayouts = &setLayout_;
        ok = vkAllocateDescriptorSets(vk, &allocate, &sets_[i]) == VK_SUCCESS;
        if (ok) {
            gpu.setObjectName(VK_OBJECT_TYPE_DESCRIPTOR_SET, reinterpret_cast<uint64_t>(sets_[i]), "ssr.set");
        }
    }
    if (!ok) {
        destroy();
        return failWith(error, "cannot create the SSR descriptors");
    }
    copyPipeline_ = gpu.createComputePipeline(layout_, module_, "csCopy", "pipeline.ssr_copy", message);
    downPipeline_ = gpu.createComputePipeline(layout_, module_, "csDown", "pipeline.ssr_down", message);
    if (copyPipeline_ == VK_NULL_HANDLE || downPipeline_ == VK_NULL_HANDLE) {
        destroy();
        return failWith(error, message.empty() ? "cannot create the SSR pipelines" : message);
    }
    return true;
}

void Ssr::destroySizeDependent() {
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
    if (historySampled_ != VK_NULL_HANDLE) {
        vkDestroyImageView(vk, historySampled_, nullptr);
        historySampled_ = VK_NULL_HANDLE;
    }
    if (!history_.isNull()) {
        device_->destroyImage(history_);
        history_ = {};
    }
    historyImage_ = VK_NULL_HANDLE;
    historyBytes_ = 0;
    width_ = height_ = historyLevels_ = 0;
}

void Ssr::destroy() {
    hiz_.destroy();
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

void Ssr::writeImage(VkDescriptorSet set, uint32_t binding, VkDescriptorType type, VkImageView view, VkImageLayout layout) {
    VkDescriptorImageInfo info{VK_NULL_HANDLE, view, layout};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = set;
    write.dstBinding = binding;
    write.descriptorCount = 1;
    write.descriptorType = type;
    write.pImageInfo = &info;
    vkUpdateDescriptorSets(gpuInternal(*device_).device.device, 1, &write, 0, nullptr);
}

bool Ssr::resize(uint32_t width, uint32_t height, VkImageView depthView, VkImageView hdrView, std::string *error) {
    STOK_PROFILE_ZONE("resize ssr");
    if (!hiz_.resize(width, height, depthView, error)) { // waits for the GPU
        return false;
    }
    destroySizeDependent();
    GpuDevice::Impl &gpu = gpuInternal(*device_);
    width_ = width;
    height_ = height;
    historyLevels_ = std::clamp(static_cast<uint32_t>(std::bit_width(std::max(width, height))) - 3u, 1u, MAX_HISTORY_LEVELS); // down to about 8 pixels
    GpuImageDesc desc;
    desc.width = width;
    desc.height = height;
    desc.mipLevels = historyLevels_;
    desc.format = GpuFormat::Rgba16Float;
    desc.usage = GpuImageUsage::Storage | GpuImageUsage::Sampled;
    desc.tag = GpuMemoryTag::RenderTarget;
    desc.name = "renderer.ssr_history";
    history_ = device_->createImage(desc, error);
    if (history_.isNull()) {
        width_ = height_ = historyLevels_ = 0;
        return false;
    }
    {
        std::lock_guard lock(gpu.resourceMutex);
        historyImage_ = gpu.images.get(history_)->image;
    }
    for (uint32_t i = 0; i < historyLevels_; ++i) {
        historyBytes_ += gpuImageLevelBytes(GpuFormat::Rgba16Float, std::max(width >> i, 1u), std::max(height >> i, 1u));
    }
    std::string message;
    bool viewsOk = true;
    for (uint32_t i = 0; i < historyLevels_ && viewsOk; ++i) {
        GpuImageViewDesc view;
        view.baseMip = i;
        view.name = "ssr.history.level.view";
        levelViews_[i] = gpu.createImageView(history_, view, message);
        viewsOk = levelViews_[i] != VK_NULL_HANDLE;
    }
    if (viewsOk) {
        GpuImageViewDesc view;
        view.mipCount = historyLevels_;
        view.name = "ssr.history.sampled.view";
        historySampled_ = gpu.createImageView(history_, view, message);
        viewsOk = historySampled_ != VK_NULL_HANDLE;
    }
    if (!viewsOk) {
        destroySizeDependent();
        return failWith(error, message);
    }
    constexpr VkDescriptorType STORAGE = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    writeImage(sets_[0], 0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, hdrView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    writeImage(sets_[0], 1, STORAGE, levelViews_[0], VK_IMAGE_LAYOUT_GENERAL);
    for (uint32_t i = 1; i < historyLevels_; ++i) {
        writeImage(sets_[i], 2, STORAGE, levelViews_[i - 1], VK_IMAGE_LAYOUT_GENERAL);
        writeImage(sets_[i], 1, STORAGE, levelViews_[i], VK_IMAGE_LAYOUT_GENERAL);
    }
    needsInit_ = true;
    STOK_LOG_INFO(SsrLog, "ssr: {}x{}, pyramid {} levels, history {} levels, {:.2f} MiB", width_, height_, hiz_.levels(), historyLevels_,
                  static_cast<double>(bytes()) / (1024.0 * 1024.0));
    return true;
}

void Ssr::recordHiz(VkCommandBuffer commands, bool build) {
    STOK_PROFILE_ZONE("ssr hiz");
    if (needsInit_) {
        VkImageMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        barrier.srcStageMask = VK_PIPELINE_STAGE_2_NONE;
        barrier.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        barrier.dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT;
        barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = historyImage_;
        barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, 1};
        VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dependency.imageMemoryBarrierCount = 1;
        dependency.pImageMemoryBarriers = &barrier;
        vkCmdPipelineBarrier2(commands, &dependency);
    }
    if (build || needsInit_) {
        hiz_.record(commands, true);
    }
    needsInit_ = false;
}

void Ssr::recordHistory(VkCommandBuffer commands, float scale) {
    STOK_PROFILE_ZONE("ssr history");
    {
        // every level is rewritten (the lit shader read last frame's earlier in this frame): drop the old contents
        VkImageMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        barrier.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        barrier.srcAccessMask = VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT;
        barrier.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        barrier.dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
        barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = historyImage_;
        barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, 1};
        VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dependency.imageMemoryBarrierCount = 1;
        dependency.pImageMemoryBarriers = &barrier;
        vkCmdPipelineBarrier2(commands, &dependency);
    }
    for (uint32_t level = 0; level < historyLevels_; ++level) {
        const uint32_t dstWidth = std::max(width_ >> level, 1u);
        const uint32_t dstHeight = std::max(height_ >> level, 1u);
        const SsrPush push{level == 0 ? width_ : std::max(width_ >> (level - 1), 1u), level == 0 ? height_ : std::max(height_ >> (level - 1), 1u), dstWidth,
                           dstHeight, scale, {0, 0, 0}};
        vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, level == 0 ? copyPipeline_ : downPipeline_);
        vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &sets_[level], 0, nullptr);
        vkCmdPushConstants(commands, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
        vkCmdDispatch(commands, (dstWidth + 7) / 8, (dstHeight + 7) / 8, 1);
        VkMemoryBarrier2 memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        memory.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        memory.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
        memory.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        memory.dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT; // the last level goes on to the next frame's lit shader
        VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dependency.memoryBarrierCount = 1;
        dependency.pMemoryBarriers = &memory;
        vkCmdPipelineBarrier2(commands, &dependency);
    }
}

} // namespace stok
