#include "render/gtao.hpp"

#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/vfs.hpp"

#include <algorithm>
#include <format>

STOK_DEFINE_LOG_CATEGORY(GtaoLog, "gtao")

namespace stok {

namespace {

bool failWith(std::string *error, const std::string &message) {
    if (error != nullptr) {
        *error = message;
    }
    return false;
}

constexpr uint32_t BINDINGS = 4;
constexpr VkDescriptorType TYPES[BINDINGS] = {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                              VK_DESCRIPTOR_TYPE_STORAGE_IMAGE};

void writeImage(VkDevice device, VkDescriptorSet set, uint32_t binding, VkImageView view, VkImageLayout layout) {
    VkDescriptorImageInfo info{VK_NULL_HANDLE, view, layout};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = set;
    write.dstBinding = binding;
    write.descriptorCount = 1;
    write.descriptorType = TYPES[binding];
    write.pImageInfo = &info;
    vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
}

} // namespace

bool Gtao::create(GpuDevice &device, Vfs &vfs, std::string *error) {
    STOK_PROFILE_ZONE("create gtao");
    device_ = &device;
    GpuDevice::Impl &gpu = gpuInternal(device);
    VkDevice vk = gpu.device.device;
    std::string readError;
    const std::optional<std::vector<uint8_t>> spirv = vfs.readFile("engine://shaders/gtao.spv", &readError);
    if (!spirv) {
        device_ = nullptr;
        return failWith(error, std::format("cannot load shader engine://shaders/gtao.spv: {}", readError));
    }
    std::string message;
    module_ = gpu.createShaderModule(spirv->data(), spirv->size(), "gtao.spv", message);
    if (module_ == VK_NULL_HANDLE) {
        device_ = nullptr;
        return failWith(error, message);
    }
    VkDescriptorSetLayoutBinding bindings[BINDINGS]{};
    for (uint32_t i = 0; i < BINDINGS; ++i) {
        bindings[i].binding = i;
        bindings[i].descriptorType = TYPES[i];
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
    const VkDescriptorPoolSize poolSizes[] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 3}};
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
        if (ok) {
            gpu.setObjectName(VK_OBJECT_TYPE_DESCRIPTOR_SET, reinterpret_cast<uint64_t>(set_), "gtao.set");
        }
    }
    if (!ok) {
        destroy();
        return failWith(error, "cannot create the GTAO descriptors");
    }
    gtaoPipeline_ = gpu.createComputePipeline(layout_, module_, "csGtao", "pipeline.gtao", message);
    denoisePipeline_ = gpu.createComputePipeline(layout_, module_, "csDenoise", "pipeline.gtao_denoise", message);
    upsamplePipeline_ = gpu.createComputePipeline(layout_, module_, "csUpsample", "pipeline.gtao_upsample", message);
    if (gtaoPipeline_ == VK_NULL_HANDLE || denoisePipeline_ == VK_NULL_HANDLE || upsamplePipeline_ == VK_NULL_HANDLE) {
        destroy();
        return failWith(error, message.empty() ? "cannot create the GTAO pipelines" : message);
    }
    return true;
}

void Gtao::destroySizeDependent() {
    if (device_ == nullptr) {
        return;
    }
    VkDevice vk = gpuInternal(*device_).device.device;
    for (VkImageView *view : {&rawView_, &blurredView_, &resultView_}) {
        if (*view != VK_NULL_HANDLE) {
            vkDestroyImageView(vk, *view, nullptr);
            *view = VK_NULL_HANDLE;
        }
    }
    for (GpuImageHandle *handle : {&raw_, &blurred_, &result_}) {
        if (!handle->isNull()) {
            device_->destroyImage(*handle);
            *handle = {};
        }
    }
    rawImage_ = blurredImage_ = resultImage_ = VK_NULL_HANDLE;
    bytes_ = 0;
    width_ = height_ = halfWidth_ = halfHeight_ = 0;
}

void Gtao::destroy() {
    if (device_ == nullptr) {
        return;
    }
    destroySizeDependent();
    VkDevice vk = gpuInternal(*device_).device.device;
    for (VkPipeline *pipeline : {&gtaoPipeline_, &denoisePipeline_, &upsamplePipeline_}) {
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

bool Gtao::makeImage(GpuImageHandle *handle, VkImage *image, VkImageView *view, uint32_t width, uint32_t height, bool sampled, const char *name,
                     std::string *error) {
    GpuDevice::Impl &gpu = gpuInternal(*device_);
    GpuImageDesc desc;
    desc.width = width;
    desc.height = height;
    desc.format = GpuFormat::R16Float;
    desc.usage = sampled ? (GpuImageUsage::Storage | GpuImageUsage::Sampled) : GpuImageUsage::Storage;
    desc.tag = GpuMemoryTag::RenderTarget;
    desc.name = name;
    *handle = device_->createImage(desc, error);
    if (handle->isNull()) {
        return false;
    }
    {
        std::lock_guard lock(gpu.resourceMutex);
        *image = gpu.images.get(*handle)->image;
    }
    GpuImageViewDesc viewDesc;
    viewDesc.name = "gtao.view";
    std::string message;
    *view = gpu.createImageView(*handle, viewDesc, message);
    if (*view == VK_NULL_HANDLE) {
        return failWith(error, message);
    }
    bytes_ += gpuImageLevelBytes(GpuFormat::R16Float, width, height);
    return true;
}

bool Gtao::resize(uint32_t width, uint32_t height, VkImageView depthView, std::string *error) {
    STOK_PROFILE_ZONE("resize gtao");
    device_->waitIdle(); // the old images and the set may still be in use by a frame in flight
    destroySizeDependent();
    width_ = width;
    height_ = height;
    halfWidth_ = std::max((width + 1) / 2, 1u);
    halfHeight_ = std::max((height + 1) / 2, 1u);
    if (!makeImage(&raw_, &rawImage_, &rawView_, halfWidth_, halfHeight_, false, "renderer.gtao_raw", error) ||
        !makeImage(&blurred_, &blurredImage_, &blurredView_, halfWidth_, halfHeight_, false, "renderer.gtao_blurred", error) ||
        !makeImage(&result_, &resultImage_, &resultView_, width, height, true, "renderer.gtao", error)) {
        destroySizeDependent();
        return false;
    }
    VkDevice vk = gpuInternal(*device_).device.device;
    writeImage(vk, set_, 0, depthView, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
    writeImage(vk, set_, 1, rawView_, VK_IMAGE_LAYOUT_GENERAL);
    writeImage(vk, set_, 2, blurredView_, VK_IMAGE_LAYOUT_GENERAL);
    writeImage(vk, set_, 3, resultView_, VK_IMAGE_LAYOUT_GENERAL);
    STOK_LOG_INFO(GtaoLog, "gtao: {}x{} (half {}x{}), {:.2f} MiB", width_, height_, halfWidth_, halfHeight_, static_cast<double>(bytes_) / (1024.0 * 1024.0));
    return true;
}

void Gtao::record(VkCommandBuffer commands, const Push &push) {
    STOK_PROFILE_ZONE("gtao");
    {
        // the half resolution images are rewritten completely: drop the old contents; the barrier also orders this frame's writes after last frame's reads
        VkImageMemoryBarrier2 barriers[2]{};
        const VkImage images[2] = {rawImage_, blurredImage_};
        for (int i = 0; i < 2; ++i) {
            barriers[i].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
            barriers[i].srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
            barriers[i].srcAccessMask = VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT;
            barriers[i].dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
            barriers[i].dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
            barriers[i].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            barriers[i].newLayout = VK_IMAGE_LAYOUT_GENERAL;
            barriers[i].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barriers[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barriers[i].image = images[i];
            barriers[i].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        }
        VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dependency.imageMemoryBarrierCount = 2;
        dependency.pImageMemoryBarriers = barriers;
        vkCmdPipelineBarrier2(commands, &dependency);
    }
    vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &set_, 0, nullptr);
    vkCmdPushConstants(commands, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
    const auto between = [&] { // the next dispatch reads what this one wrote
        VkMemoryBarrier2 memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        memory.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        memory.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
        memory.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        memory.dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
        VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dependency.memoryBarrierCount = 1;
        dependency.pMemoryBarriers = &memory;
        vkCmdPipelineBarrier2(commands, &dependency);
    };
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, gtaoPipeline_);
    vkCmdDispatch(commands, (halfWidth_ + 7) / 8, (halfHeight_ + 7) / 8, 1);
    between();
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, denoisePipeline_);
    vkCmdDispatch(commands, (halfWidth_ + 7) / 8, (halfHeight_ + 7) / 8, 1);
    between();
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, upsamplePipeline_);
    vkCmdDispatch(commands, (width_ + 7) / 8, (height_ + 7) / 8, 1);
}

} // namespace stok
