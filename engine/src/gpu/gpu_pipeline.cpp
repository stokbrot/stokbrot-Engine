// Shader modules, the graphics pipeline builder and the pipeline cache (Task 2.6). Dynamic rendering only; the cache is a
// single VkPipelineCache whose bytes the renderer saves to cache:// at shutdown and loads at startup.
#include "stok/gpu/gpu_device.hpp"
#include "gpu/gpu_device_impl.hpp"

#include "stok/core/assert.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"

#include <chrono>
#include <cstring>
#include <format>

STOK_DECLARE_LOG_CATEGORY(Gpu)

namespace stok {

namespace {

constexpr uint32_t SPIRV_MAGIC = 0x07230203;

} // namespace

bool GpuDevice::Impl::createPipelineCache(const void *data, size_t bytes, std::string &error) {
    VkPipelineCacheCreateInfo cacheInfo{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    cacheInfo.initialDataSize = bytes; // the driver checks its own header and ignores data that is not for this device
    cacheInfo.pInitialData = data;
    VkPipelineCache created = VK_NULL_HANDLE;
    if (const VkResult result = vkCreatePipelineCache(device.device, &cacheInfo, nullptr, &created); result != VK_SUCCESS) {
        error = std::format("cannot create the pipeline cache (VkResult {})", static_cast<int>(result));
        return false;
    }
    setObjectName(VK_OBJECT_TYPE_PIPELINE_CACHE, reinterpret_cast<uint64_t>(created), "gpu.pipelineCache");
    VkPipelineCache old = VK_NULL_HANDLE;
    {
        std::lock_guard lock(pipelineMutex);
        old = pipelineCache;
        if (old != VK_NULL_HANDLE) {
            vkMergePipelineCaches(device.device, created, 1, &old); // keep what the old cache learned
        }
        pipelineCache = created;
    }
    if (old != VK_NULL_HANDLE) {
        vkDestroyPipelineCache(device.device, old, nullptr);
    }
    return true;
}

void GpuDevice::Impl::destroyPipelineCache() {
    if (pipelineCache != VK_NULL_HANDLE) {
        vkDestroyPipelineCache(device.device, pipelineCache, nullptr);
        pipelineCache = VK_NULL_HANDLE;
    }
}

VkShaderModule GpuDevice::Impl::createShaderModule(const void *spirv, size_t bytes, const std::string &name, std::string &error) {
    STOK_PROFILE_ZONE("create shader module");
    uint32_t magic = 0;
    if (bytes < 20 || bytes % 4 != 0 || (std::memcpy(&magic, spirv, sizeof(magic)), magic != SPIRV_MAGIC)) {
        error = std::format("shader '{}' is not a SPIR-V binary ({} bytes{})", name, bytes,
                            bytes % 4 != 0 ? ", the size is not a multiple of 4" : (bytes < 20 ? ", too small" : ", wrong magic number"));
        return VK_NULL_HANDLE;
    }
    VkShaderModuleCreateInfo moduleInfo{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    moduleInfo.codeSize = bytes;
    // the vector it came from is aligned for uint32_t, but a caller's buffer may not be: copy into a word array
    std::vector<uint32_t> words(bytes / 4);
    std::memcpy(words.data(), spirv, bytes);
    moduleInfo.pCode = words.data();
    VkShaderModule module = VK_NULL_HANDLE;
    if (const VkResult result = vkCreateShaderModule(device.device, &moduleInfo, nullptr, &module); result != VK_SUCCESS) {
        error = std::format("cannot create shader module '{}' (VkResult {})", name, static_cast<int>(result));
        return VK_NULL_HANDLE;
    }
    setObjectName(VK_OBJECT_TYPE_SHADER_MODULE, reinterpret_cast<uint64_t>(module), name);
    std::lock_guard lock(pipelineMutex);
    ++pipelineStats.shaderModules;
    return module;
}

VkPipeline GpuDevice::Impl::createGraphicsPipeline(const GpuGraphicsPipelineDesc &desc, std::string &error) {
    STOK_PROFILE_ZONE("create graphics pipeline");
    const bool meshPipeline = desc.mesh != VK_NULL_HANDLE;
    if (desc.layout == VK_NULL_HANDLE || (desc.vertex == VK_NULL_HANDLE && !meshPipeline) || desc.fragment == VK_NULL_HANDLE) {
        error = std::format("pipeline '{}' needs a layout, a vertex (or mesh) shader and a fragment shader", desc.name);
        return VK_NULL_HANDLE;
    }

    VkPipelineShaderStageCreateInfo stages[3]{{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
                                              {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
                                              {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
    uint32_t stageCount = 0;
    if (meshPipeline) {
        if (desc.task != VK_NULL_HANDLE) {
            stages[stageCount].stage = VK_SHADER_STAGE_TASK_BIT_EXT;
            stages[stageCount].module = desc.task;
            stages[stageCount].pName = desc.taskEntry;
            ++stageCount;
        }
        stages[stageCount].stage = VK_SHADER_STAGE_MESH_BIT_EXT;
        stages[stageCount].module = desc.mesh;
        stages[stageCount].pName = desc.meshEntry;
        ++stageCount;
    } else {
        stages[stageCount].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[stageCount].module = desc.vertex;
        stages[stageCount].pName = desc.vertexEntry;
        ++stageCount;
    }
    stages[stageCount].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[stageCount].module = desc.fragment;
    stages[stageCount].pName = desc.fragmentEntry;
    ++stageCount;

    VkPipelineVertexInputStateCreateInfo vertexInput{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO}; // vertex pulling (2.7)
    VkPipelineInputAssemblyStateCreateInfo inputAssembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    inputAssembly.topology = desc.topology;
    VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport.viewportCount = 1;
    viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.polygonMode = desc.wireframe ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL;
    raster.cullMode = desc.cullMode;
    raster.frontFace = desc.frontFace;
    raster.lineWidth = 1.0f;
    raster.depthBiasEnable = desc.depthBias ? VK_TRUE : VK_FALSE; // Task 5.4a: shadow maps push their depth away from the light
    raster.depthBiasConstantFactor = desc.depthBiasConstant;
    raster.depthBiasClamp = desc.depthBiasClamp;
    raster.depthBiasSlopeFactor = desc.depthBiasSlope;
    VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineDepthStencilStateCreateInfo depthStencil{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    depthStencil.depthTestEnable = desc.depthTest ? VK_TRUE : VK_FALSE;
    depthStencil.depthWriteEnable = desc.depthWrite ? VK_TRUE : VK_FALSE;
    depthStencil.depthCompareOp = desc.depthCompare;
    depthStencil.minDepthBounds = 0.0f;
    depthStencil.maxDepthBounds = 1.0f;

    VkPipelineColorBlendAttachmentState attachment{};
    attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    if (desc.blend) {
        attachment.blendEnable = VK_TRUE;
        attachment.srcColorBlendFactor = desc.premultiplied ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_SRC_ALPHA;
        attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        attachment.colorBlendOp = VK_BLEND_OP_ADD;
        attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        attachment.alphaBlendOp = VK_BLEND_OP_ADD;
    }
    const std::vector<VkPipelineColorBlendAttachmentState> attachments(desc.colorFormats.size(), attachment);
    VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = static_cast<uint32_t>(attachments.size());
    blend.pAttachments = attachments.data();

    const VkDynamicState dynamicStates[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = dynamicStates;

    VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    rendering.colorAttachmentCount = static_cast<uint32_t>(desc.colorFormats.size());
    rendering.pColorAttachmentFormats = desc.colorFormats.data();
    rendering.depthAttachmentFormat = desc.depthFormat;

    VkPipelineCreationFeedback feedback{};
    VkPipelineCreationFeedback stageFeedback[3]{};
    VkPipelineCreationFeedbackCreateInfo feedbackInfo{VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO};
    feedbackInfo.pPipelineCreationFeedback = &feedback;
    feedbackInfo.pipelineStageCreationFeedbackCount = stageCount;
    feedbackInfo.pPipelineStageCreationFeedbacks = stageFeedback;
    rendering.pNext = &feedbackInfo;

    VkGraphicsPipelineCreateInfo pipelineInfo{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    pipelineInfo.pNext = &rendering;
    pipelineInfo.stageCount = stageCount;
    pipelineInfo.pStages = stages;
    pipelineInfo.pVertexInputState = meshPipeline ? nullptr : &vertexInput; // a mesh pipeline has neither
    pipelineInfo.pInputAssemblyState = meshPipeline ? nullptr : &inputAssembly;
    pipelineInfo.pViewportState = &viewport;
    pipelineInfo.pRasterizationState = &raster;
    pipelineInfo.pMultisampleState = &multisample;
    pipelineInfo.pDepthStencilState = &depthStencil;
    pipelineInfo.pColorBlendState = &blend;
    pipelineInfo.pDynamicState = &dynamic;
    pipelineInfo.layout = desc.layout;

    VkPipelineCache cache = VK_NULL_HANDLE;
    {
        std::lock_guard lock(pipelineMutex);
        cache = pipelineCache;
    }
    VkPipeline pipeline = VK_NULL_HANDLE;
    const auto start = std::chrono::steady_clock::now();
    const VkResult result = vkCreateGraphicsPipelines(device.device, cache, 1, &pipelineInfo, nullptr, &pipeline);
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    if (result != VK_SUCCESS) {
        error = std::format("cannot create pipeline '{}' (VkResult {})", desc.name, static_cast<int>(result));
        return VK_NULL_HANDLE;
    }
    setObjectName(VK_OBJECT_TYPE_PIPELINE, reinterpret_cast<uint64_t>(pipeline), desc.name);

    const bool hit = (feedback.flags & VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT) != 0 &&
                     (feedback.flags & VK_PIPELINE_CREATION_FEEDBACK_APPLICATION_PIPELINE_CACHE_HIT_BIT) != 0;
    {
        std::lock_guard lock(pipelineMutex);
        ++pipelineStats.created;
        pipelineStats.cacheHits += hit ? 1 : 0;
        pipelineStats.createSeconds += seconds;
    }
    STOK_LOG_INFO(Gpu, "pipeline '{}' created in {:.2f} ms{}", desc.name, seconds * 1000.0, hit ? " (pipeline cache hit)" : "");
    return pipeline;
}

bool GpuDevice::loadPipelineCache(const void *data, size_t bytes, std::string *error) {
    STOK_PROFILE_ZONE("load pipeline cache");
    std::string message;
    if (!impl_->createPipelineCache(data, bytes, message)) {
        STOK_LOG_ERROR(Gpu, "{}", message);
        if (error != nullptr) {
            *error = message;
        }
        return false;
    }
    STOK_LOG_INFO(Gpu, "pipeline cache loaded from {} bytes of data", bytes);
    return true;
}

std::vector<uint8_t> GpuDevice::pipelineCacheData() const {
    STOK_PROFILE_ZONE("get pipeline cache data");
    std::lock_guard lock(impl_->pipelineMutex);
    size_t size = 0;
    std::vector<uint8_t> data;
    if (vkGetPipelineCacheData(impl_->device.device, impl_->pipelineCache, &size, nullptr) != VK_SUCCESS) {
        return data;
    }
    data.resize(size);
    if (vkGetPipelineCacheData(impl_->device.device, impl_->pipelineCache, &size, data.data()) < VK_SUCCESS) {
        data.clear();
        return data;
    }
    data.resize(size);
    return data;
}

GpuPipelineStats GpuDevice::pipelineStats() const {
    std::lock_guard lock(impl_->pipelineMutex);
    GpuPipelineStats stats = impl_->pipelineStats;
    size_t size = 0;
    if (vkGetPipelineCacheData(impl_->device.device, impl_->pipelineCache, &size, nullptr) == VK_SUCCESS) {
        stats.cacheBytes = static_cast<int64_t>(size);
    }
    return stats;
}

} // namespace stok
