#include "render/fog.hpp"

#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/vfs.hpp"

#include <format>
#include <mutex>

STOK_DEFINE_LOG_CATEGORY(FogLog, "fog")

namespace stok {

namespace {

bool failWith(std::string *error, const std::string &message) {
    if (error != nullptr) {
        *error = message;
    }
    return false;
}

// shaders/fog.slang: 0 shadow cascades, 1 comparison sampler, 2 irradiance cube, 3 linear sampler,
// 4 history, 5 scatter out, 6 integrated out, 7 scatter in
constexpr uint32_t BINDINGS = 8;
constexpr VkDescriptorType TYPES[BINDINGS] = {
    VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLER,
    VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLER,
    VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
    VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE};

void writeImage(VkDevice device, VkDescriptorSet set, uint32_t binding, VkImageView view,
                VkImageLayout layout) {
    VkDescriptorImageInfo info{VK_NULL_HANDLE, view, layout};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = set;
    write.dstBinding = binding;
    write.descriptorCount = 1;
    write.descriptorType = TYPES[binding];
    write.pImageInfo = &info;
    vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
}

void writeSampler(VkDevice device, VkDescriptorSet set, uint32_t binding, VkSampler sampler) {
    VkDescriptorImageInfo info{sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = set;
    write.dstBinding = binding;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
    write.pImageInfo = &info;
    vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
}

} // namespace

bool Fog::makeImage(GpuImageHandle *handle, VkImage *image, VkImageView *view, const char *name,
                    std::string *error) {
    GpuDevice::Impl &gpu = gpuInternal(*device_);
    GpuImageDesc desc;
    desc.width = WIDTH;
    desc.height = HEIGHT;
    desc.layers = DEPTH;
    desc.format = GpuFormat::Rgba16Float;
    desc.usage = GpuImageUsage::Storage | GpuImageUsage::Sampled;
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
    viewDesc.kind = GpuViewKind::Image2DArray;
    viewDesc.layerCount = DEPTH;
    viewDesc.name = "fog.view";
    std::string message;
    *view = gpu.createImageView(*handle, viewDesc, message);
    if (*view == VK_NULL_HANDLE) {
        return failWith(error, message);
    }
    bytes_ += gpuImageLevelBytes(GpuFormat::Rgba16Float, WIDTH, HEIGHT) * DEPTH;
    return true;
}

bool Fog::create(GpuDevice &device, Vfs &vfs, VkImageView shadowArray, VkSampler shadowSampler,
                 VkImageView irradianceCube, VkSampler linearSampler, std::string *error) {
    STOK_PROFILE_ZONE("create fog");
    device_ = &device;
    GpuDevice::Impl &gpu = gpuInternal(device);
    VkDevice vk = gpu.device.device;
    std::string readError;
    const std::optional<std::vector<uint8_t>> spirv =
        vfs.readFile("engine://shaders/fog.spv", &readError);
    if (!spirv) {
        device_ = nullptr;
        return failWith(error,
                        std::format("cannot load shader engine://shaders/fog.spv: {}", readError));
    }
    std::string message;
    module_ = gpu.createShaderModule(spirv->data(), spirv->size(), "fog.spv", message);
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
    const VkDescriptorPoolSize poolSizes[] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 8},
                                              {VK_DESCRIPTOR_TYPE_SAMPLER, 4},
                                              {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 4}};
    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.maxSets = 2;
    poolInfo.poolSizeCount = 3;
    poolInfo.pPoolSizes = poolSizes;
    ok = ok && vkCreateDescriptorPool(vk, &poolInfo, nullptr, &pool_) == VK_SUCCESS;
    if (ok) {
        const VkDescriptorSetLayout layouts[2] = {setLayout_, setLayout_};
        VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        allocate.descriptorPool = pool_;
        allocate.descriptorSetCount = 2;
        allocate.pSetLayouts = layouts;
        ok = vkAllocateDescriptorSets(vk, &allocate, sets_) == VK_SUCCESS;
        if (ok) {
            gpu.setObjectName(VK_OBJECT_TYPE_DESCRIPTOR_SET, reinterpret_cast<uint64_t>(sets_[0]),
                              "fog.set0");
            gpu.setObjectName(VK_OBJECT_TYPE_DESCRIPTOR_SET, reinterpret_cast<uint64_t>(sets_[1]),
                              "fog.set1");
        }
    }
    if (!ok) {
        destroy();
        return failWith(error, "cannot create the fog descriptors");
    }
    scatterPipeline_ =
        gpu.createComputePipeline(layout_, module_, "csScatter", "pipeline.fog_scatter", message);
    integratePipeline_ = gpu.createComputePipeline(layout_, module_, "csIntegrate",
                                                   "pipeline.fog_integrate", message);
    if (scatterPipeline_ == VK_NULL_HANDLE || integratePipeline_ == VK_NULL_HANDLE) {
        destroy();
        return failWith(error, message.empty() ? "cannot create the fog pipelines" : message);
    }
    if (!makeImage(&scatter_[0], &scatterImage_[0], &scatterView_[0], "renderer.fog_scatter0",
                   error) ||
        !makeImage(&scatter_[1], &scatterImage_[1], &scatterView_[1], "renderer.fog_scatter1",
                   error) ||
        !makeImage(&integrated_, &integratedImage_, &integratedView_, "renderer.fog", error)) {
        destroy();
        return false;
    }
    for (uint32_t p = 0; p < 2;
         ++p) { // set p writes scatter[p] and reads the history scatter[1 - p]
        writeImage(vk, sets_[p], 0, shadowArray, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
        writeSampler(vk, sets_[p], 1, shadowSampler);
        writeImage(vk, sets_[p], 2, irradianceCube, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        writeSampler(vk, sets_[p], 3, linearSampler);
        writeImage(vk, sets_[p], 4, scatterView_[1 - p], VK_IMAGE_LAYOUT_GENERAL);
        writeImage(vk, sets_[p], 5, scatterView_[p], VK_IMAGE_LAYOUT_GENERAL);
        writeImage(vk, sets_[p], 6, integratedView_, VK_IMAGE_LAYOUT_GENERAL);
        writeImage(vk, sets_[p], 7, scatterView_[p], VK_IMAGE_LAYOUT_GENERAL);
    }
    STOK_LOG_INFO(FogLog, "fog: {}x{}x{} froxels, {:.2f} MiB", WIDTH, HEIGHT, DEPTH,
                  static_cast<double>(bytes_) / (1024.0 * 1024.0));
    return true;
}

void Fog::destroy() {
    if (device_ == nullptr) {
        return;
    }
    VkDevice vk = gpuInternal(*device_).device.device;
    for (VkImageView *view : {&scatterView_[0], &scatterView_[1], &integratedView_}) {
        if (*view != VK_NULL_HANDLE) {
            vkDestroyImageView(vk, *view, nullptr);
            *view = VK_NULL_HANDLE;
        }
    }
    for (GpuImageHandle *handle : {&scatter_[0], &scatter_[1], &integrated_}) {
        if (!handle->isNull()) {
            device_->destroyImage(*handle);
            *handle = {};
        }
    }
    scatterImage_[0] = scatterImage_[1] = integratedImage_ = VK_NULL_HANDLE;
    bytes_ = 0;
    for (VkPipeline *pipeline : {&scatterPipeline_, &integratePipeline_}) {
        if (*pipeline != VK_NULL_HANDLE) {
            vkDestroyPipeline(vk, *pipeline, nullptr);
            *pipeline = VK_NULL_HANDLE;
        }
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
    layoutsReady_ = false;
    device_ = nullptr;
}

void Fog::recordScatter(VkCommandBuffer commands, const Push &push) {
    STOK_PROFILE_ZONE("fog scatter");
    parity_ ^= 1u;
    if (!layoutsReady_) { // both volumes stay in GENERAL for good (storage writes and sampled
                          // reads)
        VkImageMemoryBarrier2 barriers[2]{};
        for (int i = 0; i < 2; ++i) {
            barriers[i].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
            barriers[i].srcStageMask = VK_PIPELINE_STAGE_2_NONE;
            barriers[i].srcAccessMask = VK_ACCESS_2_NONE;
            barriers[i].dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
            barriers[i].dstAccessMask =
                VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
            barriers[i].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            barriers[i].newLayout = VK_IMAGE_LAYOUT_GENERAL;
            barriers[i].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barriers[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barriers[i].image = scatterImage_[i];
            barriers[i].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, DEPTH};
        }
        VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dependency.imageMemoryBarrierCount = 2;
        dependency.pImageMemoryBarriers = barriers;
        vkCmdPipelineBarrier2(commands, &dependency);
        layoutsReady_ = true;
    } else { // last frame's integration read scatter[parity], last frame's scatter wrote the
             // history
        VkMemoryBarrier2 memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        memory.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        memory.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_SHADER_READ_BIT;
        memory.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        memory.dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_SHADER_READ_BIT;
        VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dependency.memoryBarrierCount = 1;
        dependency.pMemoryBarriers = &memory;
        vkCmdPipelineBarrier2(commands, &dependency);
    }
    vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1,
                            &sets_[parity_], 0, nullptr);
    vkCmdPushConstants(commands, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, scatterPipeline_);
    vkCmdDispatch(commands, WIDTH / 8, (HEIGHT + 7) / 8, DEPTH);
}

void Fog::recordIntegrate(VkCommandBuffer commands) {
    STOK_PROFILE_ZONE("fog integrate");
    VkMemoryBarrier2 memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    memory.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    memory.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    memory.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    memory.dstAccessMask =
        VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
    VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.memoryBarrierCount = 1;
    dependency.pMemoryBarriers = &memory;
    vkCmdPipelineBarrier2(commands, &dependency);
    // the push constants and the set of the scatter dispatch are still bound (same layout); the
    // pipeline changes
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, integratePipeline_);
    vkCmdDispatch(commands, WIDTH / 8, (HEIGHT + 7) / 8, 1);
}

} // namespace stok
