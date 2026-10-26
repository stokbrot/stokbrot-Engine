#include "render/taa.hpp"

#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/vfs.hpp"

#include <format>

STOK_DECLARE_LOG_CATEGORY(Render)

namespace stok {

namespace {

bool failWith(std::string *error, const std::string &message) {
    if (error != nullptr) {
        *error = message;
    }
    return false;
}

constexpr uint32_t BINDINGS = 8;
constexpr VkDescriptorType TYPES[BINDINGS] = {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                              VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLER,
                                              VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE};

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

bool Taa::create(GpuDevice &device, Vfs &vfs, std::string *error) {
    STOK_PROFILE_ZONE("create taa");
    device_ = &device;
    GpuDevice::Impl &gpu = gpuInternal(device);
    VkDevice vk = gpu.device.device;
    std::string readError;
    const std::optional<std::vector<uint8_t>> spirv = vfs.readFile("engine://shaders/taa.spv", &readError);
    if (!spirv) {
        device_ = nullptr;
        return failWith(error, std::format("cannot load shader engine://shaders/taa.spv: {}", readError));
    }
    std::string message;
    module_ = gpu.createShaderModule(spirv->data(), spirv->size(), "taa.spv", message);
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
    const VkDescriptorPoolSize poolSizes[] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 10}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 4}, {VK_DESCRIPTOR_TYPE_SAMPLER, 2}};
    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.maxSets = 2;
    poolInfo.poolSizeCount = 3;
    poolInfo.pPoolSizes = poolSizes;
    ok = ok && vkCreateDescriptorPool(vk, &poolInfo, nullptr, &pool_) == VK_SUCCESS;
    for (uint32_t i = 0; ok && i < 2; ++i) {
        VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        allocate.descriptorPool = pool_;
        allocate.descriptorSetCount = 1;
        allocate.pSetLayouts = &setLayout_;
        ok = vkAllocateDescriptorSets(vk, &allocate, &sets_[i]) == VK_SUCCESS;
        if (ok) {
            gpu.setObjectName(VK_OBJECT_TYPE_DESCRIPTOR_SET, reinterpret_cast<uint64_t>(sets_[i]), "taa.set");
        }
    }
    if (ok) {
        GpuSamplerDesc samplerDesc;
        samplerDesc.name = "taa.sampler";
        sampler_ = gpu.createSampler(samplerDesc, message); // linear, clamp to edge
        ok = sampler_ != VK_NULL_HANDLE;
    }
    if (!ok) {
        destroy();
        return failWith(error, message.empty() ? "cannot create the TAA descriptors" : message);
    }
    for (VkDescriptorSet set : sets_) {
        VkDescriptorImageInfo info{sampler_, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = set;
        write.dstBinding = 5;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
        write.pImageInfo = &info;
        vkUpdateDescriptorSets(vk, 1, &write, 0, nullptr);
    }
    pipeline_ = gpu.createComputePipeline(layout_, module_, "csTaa", "pipeline.taa", message);
    showPipeline_ = gpu.createComputePipeline(layout_, module_, "csShow", "pipeline.taa_view", message);
    if (pipeline_ == VK_NULL_HANDLE || showPipeline_ == VK_NULL_HANDLE) {
        destroy();
        return failWith(error, message.empty() ? "cannot create the TAA pipeline" : message);
    }
    return true;
}

void Taa::destroySizeDependent() {
    if (device_ == nullptr) {
        return;
    }
    VkDevice vk = gpuInternal(*device_).device.device;
    for (int i = 0; i < 2; ++i) {
        if (views_[i] != VK_NULL_HANDLE) {
            vkDestroyImageView(vk, views_[i], nullptr);
            views_[i] = VK_NULL_HANDLE;
        }
        if (!histories_[i].isNull()) {
            device_->destroyImage(histories_[i]);
            histories_[i] = {};
        }
        images_[i] = VK_NULL_HANDLE;
    }
    bytes_ = 0;
    outputWidth_ = outputHeight_ = inputWidth_ = inputHeight_ = 0;
}

void Taa::destroy() {
    if (device_ == nullptr) {
        return;
    }
    destroySizeDependent();
    VkDevice vk = gpuInternal(*device_).device.device;
    for (VkPipeline *pipeline : {&pipeline_, &showPipeline_}) {
        if (*pipeline != VK_NULL_HANDLE) {
            vkDestroyPipeline(vk, *pipeline, nullptr);
            *pipeline = VK_NULL_HANDLE;
        }
    }
    if (sampler_ != VK_NULL_HANDLE) {
        vkDestroySampler(vk, sampler_, nullptr);
        sampler_ = VK_NULL_HANDLE;
    }
    if (pool_ != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(vk, pool_, nullptr);
        pool_ = VK_NULL_HANDLE;
        sets_[0] = sets_[1] = VK_NULL_HANDLE;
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

bool Taa::resize(uint32_t outputWidth, uint32_t outputHeight, uint32_t inputWidth, uint32_t inputHeight, VkImageView currentView,
                 VkImageView velocityView, VkImageView depthView, VkImageView exposureView, VkImageView pictureView, std::string *error) {
    STOK_PROFILE_ZONE("resize taa");
    device_->waitIdle(); // the old images and the sets may still be in use by a frame in flight
    destroySizeDependent();
    GpuDevice::Impl &gpu = gpuInternal(*device_);
    std::string message;
    for (int i = 0; i < 2; ++i) {
        GpuImageDesc desc;
        desc.width = outputWidth;
        desc.height = outputHeight;
        desc.format = GpuFormat::Rgba16Float;
        desc.usage = GpuImageUsage::Storage | GpuImageUsage::Sampled | GpuImageUsage::TransferSrc; // the HDR capture copies the resolved one
        desc.tag = GpuMemoryTag::RenderTarget;
        desc.name = i == 0 ? "renderer.taa_history0" : "renderer.taa_history1";
        histories_[i] = device_->createImage(desc, error);
        if (histories_[i].isNull()) {
            destroySizeDependent();
            return false;
        }
        {
            std::lock_guard lock(gpu.resourceMutex);
            images_[i] = gpu.images.get(histories_[i])->image;
        }
        GpuImageViewDesc viewDesc;
        viewDesc.name = "taa.history.view";
        views_[i] = gpu.createImageView(histories_[i], viewDesc, message);
        if (views_[i] == VK_NULL_HANDLE) {
            destroySizeDependent();
            return failWith(error, message);
        }
        bytes_ += gpuImageLevelBytes(GpuFormat::Rgba16Float, outputWidth, outputHeight);
    }
    outputWidth_ = outputWidth;
    outputHeight_ = outputHeight;
    inputWidth_ = inputWidth;
    inputHeight_ = inputHeight;
    VkDevice vk = gpu.device.device;
    constexpr VkImageLayout READ = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    for (uint32_t parity = 0; parity < 2; ++parity) {
        writeImage(vk, sets_[parity], 0, currentView, READ);
        writeImage(vk, sets_[parity], 1, velocityView, READ);
        writeImage(vk, sets_[parity], 2, depthView, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
        writeImage(vk, sets_[parity], 3, views_[1 - parity], READ);
        writeImage(vk, sets_[parity], 4, views_[parity], VK_IMAGE_LAYOUT_GENERAL);
        writeImage(vk, sets_[parity], 6, exposureView, READ);
        writeImage(vk, sets_[parity], 7, pictureView, VK_IMAGE_LAYOUT_GENERAL);
    }
    STOK_LOG_INFO(Render, "taa: history {}x{} from {}x{}, {:.2f} MiB", outputWidth, outputHeight, inputWidth, inputHeight,
                  static_cast<double>(bytes_) / (1024.0 * 1024.0));
    return true;
}

void Taa::record(VkCommandBuffer commands, uint32_t parity, const Push &push) {
    STOK_PROFILE_ZONE("taa resolve");
    lastPush_ = push;
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_);
    vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &sets_[parity], 0, nullptr);
    vkCmdPushConstants(commands, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
    vkCmdDispatch(commands, (outputWidth_ + 7) / 8, (outputHeight_ + 7) / 8, 1);
}

void Taa::recordShow(VkCommandBuffer commands, uint32_t parity) {
    STOK_PROFILE_ZONE("taa view");
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, showPipeline_);
    vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &sets_[parity], 0, nullptr);
    vkCmdPushConstants(commands, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(lastPush_), &lastPush_);
    vkCmdDispatch(commands, (outputWidth_ + 7) / 8, (outputHeight_ + 7) / 8, 1);
}

} // namespace stok

