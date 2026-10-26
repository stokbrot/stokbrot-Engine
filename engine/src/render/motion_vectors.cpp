#include "render/motion_vectors.hpp"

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

} // namespace

bool MotionVectors::create(GpuDevice &device, Vfs &vfs, std::string *error) {
    STOK_PROFILE_ZONE("create motion vectors");
    device_ = &device;
    GpuDevice::Impl &gpu = gpuInternal(device);
    VkDevice vk = gpu.device.device;
    std::string readError;
    const std::optional<std::vector<uint8_t>> spirv = vfs.readFile("engine://shaders/velocity_camera.spv", &readError);
    if (!spirv) {
        device_ = nullptr;
        return failWith(error, std::format("cannot load shader engine://shaders/velocity_camera.spv: {}", readError));
    }
    std::string message;
    module_ = gpu.createShaderModule(spirv->data(), spirv->size(), "velocity_camera.spv", message);
    if (module_ == VK_NULL_HANDLE) {
        device_ = nullptr;
        return failWith(error, message);
    }
    const VkDescriptorType types[3] = {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE};
    VkDescriptorSetLayoutBinding bindings[3]{};
    for (uint32_t i = 0; i < 3; ++i) {
        bindings[i].binding = i;
        bindings[i].descriptorType = types[i];
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    VkDescriptorSetLayoutCreateInfo setInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    setInfo.bindingCount = 3;
    setInfo.pBindings = bindings;
    bool ok = vkCreateDescriptorSetLayout(vk, &setInfo, nullptr, &setLayout_) == VK_SUCCESS;
    const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Push)};
    VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layoutInfo.setLayoutCount = 1;
    layoutInfo.pSetLayouts = &setLayout_;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &range;
    ok = ok && vkCreatePipelineLayout(vk, &layoutInfo, nullptr, &layout_) == VK_SUCCESS;
    const VkDescriptorPoolSize poolSizes[] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2}};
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
        return failWith(error, "cannot create the motion vector descriptors");
    }
    gpu.setObjectName(VK_OBJECT_TYPE_DESCRIPTOR_SET, reinterpret_cast<uint64_t>(set_), "velocity.set");
    cameraPipeline_ = gpu.createComputePipeline(layout_, module_, "csCamera", "pipeline.velocity_camera", message);
    showPipeline_ = gpu.createComputePipeline(layout_, module_, "csShow", "pipeline.velocity_view", message);
    if (cameraPipeline_ == VK_NULL_HANDLE || showPipeline_ == VK_NULL_HANDLE) {
        destroy();
        return failWith(error, message.empty() ? "cannot create the motion vector pipelines" : message);
    }
    return true;
}

void MotionVectors::destroySizeDependent() {
    if (device_ == nullptr) {
        return;
    }
    if (view_ != VK_NULL_HANDLE) {
        vkDestroyImageView(gpuInternal(*device_).device.device, view_, nullptr);
        view_ = VK_NULL_HANDLE;
    }
    if (!velocity_.isNull()) {
        device_->destroyImage(velocity_);
        velocity_ = {};
    }
    image_ = VK_NULL_HANDLE;
    bytes_ = 0;
    width_ = height_ = 0;
}

void MotionVectors::destroy() {
    if (device_ == nullptr) {
        return;
    }
    destroySizeDependent();
    VkDevice vk = gpuInternal(*device_).device.device;
    for (const VkPipeline pipeline : {cameraPipeline_, showPipeline_}) {
        if (pipeline != VK_NULL_HANDLE) {
            vkDestroyPipeline(vk, pipeline, nullptr);
        }
    }
    cameraPipeline_ = showPipeline_ = VK_NULL_HANDLE;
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

bool MotionVectors::resize(uint32_t width, uint32_t height, VkImageView depthView, VkImageView pictureView, std::string *error) {
    STOK_PROFILE_ZONE("resize motion vectors");
    device_->waitIdle(); // the old image and the set may still be in use by a frame in flight
    destroySizeDependent();
    GpuDevice::Impl &gpu = gpuInternal(*device_);
    GpuImageDesc desc;
    desc.width = width;
    desc.height = height;
    desc.format = GpuFormat::Rg16Float;
    desc.usage = GpuImageUsage::Storage | GpuImageUsage::Sampled | GpuImageUsage::ColorTarget;
    desc.tag = GpuMemoryTag::RenderTarget;
    desc.name = "renderer.velocity";
    velocity_ = device_->createImage(desc, error);
    if (velocity_.isNull()) {
        return false;
    }
    {
        std::lock_guard lock(gpu.resourceMutex);
        image_ = gpu.images.get(velocity_)->image;
    }
    std::string message;
    GpuImageViewDesc viewDesc;
    viewDesc.name = "velocity.view";
    view_ = gpu.createImageView(velocity_, viewDesc, message);
    if (view_ == VK_NULL_HANDLE) {
        destroySizeDependent();
        return failWith(error, message);
    }
    width_ = width;
    height_ = height;
    bytes_ = gpuImageLevelBytes(GpuFormat::Rg16Float, width, height);
    VkDevice vk = gpu.device.device;
    writeImage(vk, set_, 0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, depthView, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
    writeImage(vk, set_, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, view_, VK_IMAGE_LAYOUT_GENERAL);
    writeImage(vk, set_, 2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, pictureView, VK_IMAGE_LAYOUT_GENERAL);
    STOK_LOG_INFO(Render, "motion vectors: {}x{}, {:.2f} MiB", width, height, static_cast<double>(bytes_) / (1024.0 * 1024.0));
    return true;
}

void MotionVectors::recordCamera(VkCommandBuffer commands, const Push &push) {
    STOK_PROFILE_ZONE("velocity camera");
    lastPush_ = push;
    lastPush_.width = width_;
    lastPush_.height = height_;
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, cameraPipeline_);
    vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &set_, 0, nullptr);
    vkCmdPushConstants(commands, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(lastPush_), &lastPush_);
    vkCmdDispatch(commands, (width_ + 7) / 8, (height_ + 7) / 8, 1);
}

void MotionVectors::recordShow(VkCommandBuffer commands) {
    STOK_PROFILE_ZONE("velocity view");
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, showPipeline_);
    vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &set_, 0, nullptr);
    vkCmdPushConstants(commands, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(lastPush_), &lastPush_);
    vkCmdDispatch(commands, (width_ + 7) / 8, (height_ + 7) / 8, 1);
}

} // namespace stok
