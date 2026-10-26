#include "render/fsr.hpp"

#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/vfs.hpp"

#include <cmath>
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

constexpr VkShaderStageFlags PUSH_STAGES = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

} // namespace

bool Fsr::create(GpuDevice &device, Vfs &vfs, std::string *error) {
    STOK_PROFILE_ZONE("create fsr");
    device_ = &device;
    GpuDevice::Impl &gpu = gpuInternal(device);
    VkDevice vk = gpu.device.device;
    std::string readError;
    const std::optional<std::vector<uint8_t>> spirv = vfs.readFile("engine://shaders/fsr.spv", &readError);
    if (!spirv) {
        device_ = nullptr;
        return failWith(error, std::format("cannot load shader engine://shaders/fsr.spv: {}", readError));
    }
    std::string message;
    module_ = gpu.createShaderModule(spirv->data(), spirv->size(), "fsr.spv", message);
    if (module_ == VK_NULL_HANDLE) {
        device_ = nullptr;
        return failWith(error, message);
    }
    VkDescriptorSetLayoutBinding bindings[2]{};
    bindings[0].binding = 0;
    bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    bindings[0].descriptorCount = 1;
    bindings[0].stageFlags = PUSH_STAGES;
    bindings[1].binding = 1;
    bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    bindings[1].descriptorCount = 1;
    bindings[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    VkDescriptorSetLayoutCreateInfo setInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    setInfo.bindingCount = 2;
    setInfo.pBindings = bindings;
    bool ok = vkCreateDescriptorSetLayout(vk, &setInfo, nullptr, &setLayout_) == VK_SUCCESS;
    const VkPushConstantRange range{PUSH_STAGES, 0, sizeof(Push)};
    VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layoutInfo.setLayoutCount = 1;
    layoutInfo.pSetLayouts = &setLayout_;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &range;
    ok = ok && vkCreatePipelineLayout(vk, &layoutInfo, nullptr, &layout_) == VK_SUCCESS;
    const VkDescriptorPoolSize poolSizes[] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 2}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2}};
    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.maxSets = 2;
    poolInfo.poolSizeCount = 2;
    poolInfo.pPoolSizes = poolSizes;
    ok = ok && vkCreateDescriptorPool(vk, &poolInfo, nullptr, &pool_) == VK_SUCCESS;
    VkDescriptorSet *sets[2] = {&easuSet_, &rcasSet_};
    const char *setNames[2] = {"fsr.easuSet", "fsr.rcasSet"};
    for (uint32_t i = 0; ok && i < 2; ++i) {
        VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        allocate.descriptorPool = pool_;
        allocate.descriptorSetCount = 1;
        allocate.pSetLayouts = &setLayout_;
        ok = vkAllocateDescriptorSets(vk, &allocate, sets[i]) == VK_SUCCESS;
        if (ok) {
            gpu.setObjectName(VK_OBJECT_TYPE_DESCRIPTOR_SET, reinterpret_cast<uint64_t>(*sets[i]), setNames[i]);
        }
    }
    if (ok) {
        easuPipeline_ = gpu.createComputePipeline(layout_, module_, "csEasu", "pipeline.fsr_easu", message);
        checkerPipeline_ = gpu.createComputePipeline(layout_, module_, "csChecker", "pipeline.render_scale", message);
        GpuGraphicsPipelineDesc desc;
        desc.name = "pipeline.fsr_rcas";
        desc.layout = layout_;
        desc.vertex = module_;
        desc.fragment = module_;
        desc.vertexEntry = "vsRcas";
        desc.fragmentEntry = "fsRcas";
        desc.colorFormats = {VK_FORMAT_R8G8B8A8_UNORM};
        desc.cullMode = VK_CULL_MODE_NONE;
        rcasPipeline_ = gpu.createGraphicsPipeline(desc, message);
        ok = easuPipeline_ != VK_NULL_HANDLE && checkerPipeline_ != VK_NULL_HANDLE && rcasPipeline_ != VK_NULL_HANDLE;
    }
    if (!ok) {
        destroy();
        return failWith(error, message.empty() ? "cannot create the FSR pipelines" : message);
    }
    return true;
}

void Fsr::releaseUpscaled() {
    VkDevice vk = gpuInternal(*device_).device.device;
    if (upscaledView_ != VK_NULL_HANDLE) {
        vkDestroyImageView(vk, upscaledView_, nullptr);
        upscaledView_ = VK_NULL_HANDLE;
    }
    if (!upscaled_.isNull()) {
        device_->destroyImage(upscaled_);
        upscaled_ = {};
    }
    upscaledVk_ = VK_NULL_HANDLE;
    upscaledWidth_ = upscaledHeight_ = 0;
    upscaledBytes_ = 0;
}

void Fsr::releaseLdr() {
    VkDevice vk = gpuInternal(*device_).device.device;
    for (VkImageView *view : {&ldrSrgbView_, &ldrUnormView_}) {
        if (*view != VK_NULL_HANDLE) {
            vkDestroyImageView(vk, *view, nullptr);
            *view = VK_NULL_HANDLE;
        }
    }
    if (!ldr_.isNull()) {
        device_->destroyImage(ldr_);
        ldr_ = {};
    }
    ldrVk_ = VK_NULL_HANDLE;
    ldrWidth_ = ldrHeight_ = 0;
    ldrBytes_ = 0;
}

void Fsr::releaseImages() {
    if (device_ == nullptr || (upscaled_.isNull() && ldr_.isNull())) {
        return;
    }
    device_->waitIdle(); // a frame in flight may still use them
    releaseUpscaled();
    releaseLdr();
    bytes_ = 0;
}

void Fsr::destroy() {
    if (device_ == nullptr) {
        return;
    }
    releaseImages();
    VkDevice vk = gpuInternal(*device_).device.device;
    for (VkPipeline *pipeline : {&easuPipeline_, &checkerPipeline_, &rcasPipeline_}) {
        if (*pipeline != VK_NULL_HANDLE) {
            vkDestroyPipeline(vk, *pipeline, nullptr);
            *pipeline = VK_NULL_HANDLE;
        }
    }
    if (pool_ != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(vk, pool_, nullptr);
        pool_ = VK_NULL_HANDLE;
        easuSet_ = rcasSet_ = VK_NULL_HANDLE;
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

bool Fsr::ensureUpscaled(uint32_t width, uint32_t height, VkImageView sourceView, std::string *error) {
    if (!upscaled_.isNull() && upscaledWidth_ == width && upscaledHeight_ == height) {
        return true;
    }
    STOK_PROFILE_ZONE("fsr upscaled image");
    device_->waitIdle();
    releaseUpscaled();
    GpuDevice::Impl &gpu = gpuInternal(*device_);
    GpuImageDesc desc;
    desc.width = width;
    desc.height = height;
    desc.format = GpuFormat::Rgba16Float;
    desc.usage = GpuImageUsage::Storage | GpuImageUsage::Sampled | GpuImageUsage::TransferSrc; // the HDR capture copies it
    desc.tag = GpuMemoryTag::RenderTarget;
    desc.name = "renderer.fsr_upscaled";
    upscaled_ = device_->createImage(desc, error);
    if (upscaled_.isNull()) {
        return false;
    }
    {
        std::lock_guard lock(gpu.resourceMutex);
        upscaledVk_ = gpu.images.get(upscaled_)->image;
    }
    std::string message;
    GpuImageViewDesc viewDesc;
    viewDesc.name = "fsr.upscaled.view";
    upscaledView_ = gpu.createImageView(upscaled_, viewDesc, message);
    if (upscaledView_ == VK_NULL_HANDLE) {
        releaseUpscaled();
        return failWith(error, message);
    }
    upscaledWidth_ = width;
    upscaledHeight_ = height;
    upscaledBytes_ = gpuImageLevelBytes(GpuFormat::Rgba16Float, width, height);
    bytes_ = upscaledBytes_ + ldrBytes_;
    writeImage(gpu.device.device, easuSet_, 0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, sourceView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    writeImage(gpu.device.device, easuSet_, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, upscaledView_, VK_IMAGE_LAYOUT_GENERAL);
    STOK_LOG_INFO(Render, "fsr: upscaled picture {}x{}, {:.2f} MiB", width, height, static_cast<double>(upscaledBytes_) / (1024.0 * 1024.0));
    return true;
}

bool Fsr::ensureLdr(uint32_t width, uint32_t height, std::string *error) {
    if (!ldr_.isNull() && ldrWidth_ == width && ldrHeight_ == height) {
        return true;
    }
    STOK_PROFILE_ZONE("fsr ldr image");
    device_->waitIdle();
    releaseLdr();
    GpuDevice::Impl &gpu = gpuInternal(*device_);
    GpuImageDesc desc;
    desc.width = width;
    desc.height = height;
    desc.format = GpuFormat::Rgba8Srgb;
    desc.usage = GpuImageUsage::ColorTarget | GpuImageUsage::Sampled;
    desc.mutableFormat = true; // the tonemap writes through the sRGB view, RCAS reads the encoded values through a UNORM view
    desc.tag = GpuMemoryTag::RenderTarget;
    desc.name = "renderer.fsr_ldr";
    ldr_ = device_->createImage(desc, error);
    if (ldr_.isNull()) {
        return false;
    }
    {
        std::lock_guard lock(gpu.resourceMutex);
        ldrVk_ = gpu.images.get(ldr_)->image;
    }
    std::string message;
    GpuImageViewDesc viewDesc;
    viewDesc.name = "fsr.ldr.srgb_view";
    ldrSrgbView_ = gpu.createImageView(ldr_, viewDesc, message);
    viewDesc.name = "fsr.ldr.unorm_view";
    viewDesc.format = GpuFormat::Rgba8Unorm;
    viewDesc.useImageFormat = false;
    ldrUnormView_ = gpu.createImageView(ldr_, viewDesc, message);
    if (ldrSrgbView_ == VK_NULL_HANDLE || ldrUnormView_ == VK_NULL_HANDLE) {
        releaseLdr();
        return failWith(error, message);
    }
    ldrWidth_ = width;
    ldrHeight_ = height;
    ldrBytes_ = gpuImageLevelBytes(GpuFormat::Rgba8Srgb, width, height);
    bytes_ = upscaledBytes_ + ldrBytes_;
    writeImage(gpu.device.device, rcasSet_, 0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, ldrUnormView_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    STOK_LOG_INFO(Render, "fsr: ldr picture {}x{} for RCAS", width, height);
    return true;
}

Fsr::Push Fsr::makePush(uint32_t outputWidth, uint32_t outputHeight, uint32_t inputWidth, uint32_t inputHeight, float rcasStops) {
    Push push{};
    const float ow = static_cast<float>(outputWidth), oh = static_cast<float>(outputHeight);
    const float iw = static_cast<float>(inputWidth), ih = static_cast<float>(inputHeight);
    // FsrEasuCon
    push.con0[0] = iw / ow;
    push.con0[1] = ih / oh;
    push.con0[2] = 0.5f * iw / ow - 0.5f;
    push.con0[3] = 0.5f * ih / oh - 0.5f;
    push.con1[0] = 1.0f / iw;
    push.con1[1] = 1.0f / ih;
    push.con1[2] = 1.0f / iw;
    push.con1[3] = -1.0f / ih;
    push.con2[0] = -1.0f / iw;
    push.con2[1] = 2.0f / ih;
    push.con2[2] = 1.0f / iw;
    push.con2[3] = 2.0f / ih;
    push.con3[1] = 4.0f / ih;
    push.params[0] = std::exp2(-rcasStops);
    push.sizes[0] = outputWidth;
    push.sizes[1] = outputHeight;
    push.sizes[2] = inputWidth;
    push.sizes[3] = inputHeight;
    return push;
}

void Fsr::recordEasu(VkCommandBuffer commands, const Push &push) {
    STOK_PROFILE_ZONE("fsr easu");
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, easuPipeline_);
    vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &easuSet_, 0, nullptr);
    vkCmdPushConstants(commands, layout_, PUSH_STAGES, 0, sizeof(push), &push);
    vkCmdDispatch(commands, (push.sizes[0] + 7) / 8, (push.sizes[1] + 7) / 8, 1);
}

void Fsr::recordChecker(VkCommandBuffer commands, const Push &push) {
    STOK_PROFILE_ZONE("render scale view");
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, checkerPipeline_);
    vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &easuSet_, 0, nullptr);
    vkCmdPushConstants(commands, layout_, PUSH_STAGES, 0, sizeof(push), &push);
    vkCmdDispatch(commands, (push.sizes[0] + 7) / 8, (push.sizes[1] + 7) / 8, 1);
}

void Fsr::recordRcas(VkCommandBuffer commands, VkImageView targetView, const Push &push) {
    STOK_PROFILE_ZONE("fsr rcas");
    VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    color.imageView = targetView;
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; // the triangle covers every pixel
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    const VkRect2D area{{0, 0}, {push.sizes[0], push.sizes[1]}};
    VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
    rendering.renderArea = area;
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachments = &color;
    vkCmdBeginRendering(commands, &rendering);
    const VkViewport viewport{0.0f, 0.0f, static_cast<float>(push.sizes[0]), static_cast<float>(push.sizes[1]), 0.0f, 1.0f};
    vkCmdSetViewport(commands, 0, 1, &viewport);
    vkCmdSetScissor(commands, 0, 1, &area);
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, rcasPipeline_);
    vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &rcasSet_, 0, nullptr);
    vkCmdPushConstants(commands, layout_, PUSH_STAGES, 0, sizeof(push), &push);
    vkCmdDraw(commands, 3, 1, 0, 0);
    vkCmdEndRendering(commands);
}

} // namespace stok
