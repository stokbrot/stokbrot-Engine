// Real-GPU workloads for the compute, view, sampler and depth-bias features of the GPU layer (Task 5.4a); see stok/gpu/gpu_probe.hpp.
#include "stok/gpu/gpu_probe.hpp"
#include "gpu/gpu_device_impl.hpp"

#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"

#include <cstring>
#include <format>
#include <functional>

STOK_DECLARE_LOG_CATEGORY(Gpu)

namespace stok {

namespace {

struct ProbePush {
    uint32_t ints[4];
    float floats[4];
};
static_assert(sizeof(ProbePush) == 32);

// Binding numbers of shaders/probe.slang.
constexpr uint32_t BIND_BUF_OUT = 0, BIND_IMG_OUT = 1, BIND_FACE_ARRAY = 2, BIND_FACE_SINGLE = 3, BIND_CUBE = 4, BIND_CUBE_SAMPLER = 5,
                   BIND_CUBE_OUT = 6, BIND_DEPTH = 7, BIND_DEPTH_SAMPLER = 8, BIND_COMPARE_OUT = 9;

constexpr VkShaderStageFlags PUSH_STAGES = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_VERTEX_BIT;

// Owns every Vulkan object and resource a probe makes and frees them when it goes out of scope. The GPU is idle by then because every probe
// waits for its one-shot submit.
class Probe {
  public:
    Probe(GpuDevice &device, std::string *error) : device_(device), gpu_(gpuInternal(device)), error_(error) {}
    ~Probe() {
        VkDevice vk = gpu_.device.device;
        for (VkPipeline pipeline : pipelines_) {
            vkDestroyPipeline(vk, pipeline, nullptr);
        }
        for (VkImageView view : views_) {
            vkDestroyImageView(vk, view, nullptr);
        }
        for (VkSampler sampler : samplers_) {
            vkDestroySampler(vk, sampler, nullptr);
        }
        if (pool_ != VK_NULL_HANDLE) {
            vkDestroyDescriptorPool(vk, pool_, nullptr);
        }
        if (layout_ != VK_NULL_HANDLE) {
            vkDestroyPipelineLayout(vk, layout_, nullptr);
        }
        if (setLayout_ != VK_NULL_HANDLE) {
            vkDestroyDescriptorSetLayout(vk, setLayout_, nullptr);
        }
        if (module_ != VK_NULL_HANDLE) {
            vkDestroyShaderModule(vk, module_, nullptr);
        }
        for (GpuBufferHandle buffer : buffers_) {
            device_.destroyBuffer(buffer);
        }
        for (GpuImageHandle image : images_) {
            device_.destroyImage(image);
        }
    }

    bool fail(const std::string &message) {
        if (error_ != nullptr) {
            *error_ = message;
        }
        STOK_LOG_ERROR(Gpu, "probe: {}", message);
        return false;
    }

    // The shader module, one descriptor set layout with every binding of probe.slang, the pipeline layout and a pool for the sets.
    bool init(std::span<const uint8_t> spirv) {
        std::string message;
        module_ = gpu_.createShaderModule(spirv.data(), spirv.size(), "probe.spv", message);
        if (module_ == VK_NULL_HANDLE) {
            return fail(message);
        }
        const VkDescriptorType types[10] = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                            VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLER,
                                            VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLER,
                                            VK_DESCRIPTOR_TYPE_STORAGE_BUFFER};
        VkDescriptorSetLayoutBinding bindings[10]{};
        for (uint32_t i = 0; i < 10; ++i) {
            bindings[i].binding = i;
            bindings[i].descriptorType = types[i];
            bindings[i].descriptorCount = 1;
            bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        }
        VkDescriptorSetLayoutCreateInfo setInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        setInfo.bindingCount = 10;
        setInfo.pBindings = bindings;
        VkDevice vk = gpu_.device.device;
        if (vkCreateDescriptorSetLayout(vk, &setInfo, nullptr, &setLayout_) != VK_SUCCESS) {
            return fail("cannot create the descriptor set layout");
        }
        const VkPushConstantRange range{PUSH_STAGES, 0, sizeof(ProbePush)};
        VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        layoutInfo.setLayoutCount = 1;
        layoutInfo.pSetLayouts = &setLayout_;
        layoutInfo.pushConstantRangeCount = 1;
        layoutInfo.pPushConstantRanges = &range;
        if (vkCreatePipelineLayout(vk, &layoutInfo, nullptr, &layout_) != VK_SUCCESS) {
            return fail("cannot create the pipeline layout");
        }
        const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 64}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 64},
                                              {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 64}, {VK_DESCRIPTOR_TYPE_SAMPLER, 64}};
        VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        poolInfo.maxSets = 16;
        poolInfo.poolSizeCount = 4;
        poolInfo.pPoolSizes = sizes;
        if (vkCreateDescriptorPool(vk, &poolInfo, nullptr, &pool_) != VK_SUCCESS) {
            return fail("cannot create the descriptor pool");
        }
        return true;
    }

    VkDescriptorSet newSet() {
        VkDescriptorSetAllocateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        info.descriptorPool = pool_;
        info.descriptorSetCount = 1;
        info.pSetLayouts = &setLayout_;
        VkDescriptorSet set = VK_NULL_HANDLE;
        vkAllocateDescriptorSets(gpu_.device.device, &info, &set);
        return set;
    }

    GpuBufferHandle newBuffer(uint64_t size, GpuBufferUsage usage, const std::string &name) {
        std::string message;
        GpuBufferDesc desc;
        desc.size = size;
        desc.usage = usage;
        desc.location = GpuMemoryLocation::Readback;
        desc.tag = GpuMemoryTag::Readback;
        desc.name = name;
        const GpuBufferHandle handle = device_.createBuffer(desc, &message);
        if (handle.isNull()) {
            fail(message);
        } else {
            buffers_.push_back(handle);
        }
        return handle;
    }
    GpuImageHandle newImage(const GpuImageDesc &desc) {
        std::string message;
        const GpuImageHandle handle = device_.createImage(desc, &message);
        if (handle.isNull()) {
            fail(message);
        } else {
            images_.push_back(handle);
        }
        return handle;
    }
    VkImageView newView(GpuImageHandle image, const GpuImageViewDesc &desc) {
        std::string message;
        const VkImageView view = gpu_.createImageView(image, desc, message);
        if (view == VK_NULL_HANDLE) {
            fail(message);
        } else {
            views_.push_back(view);
        }
        return view;
    }
    VkSampler newSampler(const GpuSamplerDesc &desc) {
        std::string message;
        const VkSampler sampler = gpu_.createSampler(desc, message);
        if (sampler == VK_NULL_HANDLE) {
            fail(message);
        } else {
            samplers_.push_back(sampler);
        }
        return sampler;
    }
    VkPipeline newComputePipeline(const char *entry) {
        std::string message;
        const VkPipeline pipeline = gpu_.createComputePipeline(layout_, module_, entry, entry, message);
        if (pipeline == VK_NULL_HANDLE) {
            fail(message);
        } else {
            pipelines_.push_back(pipeline);
        }
        return pipeline;
    }
    VkPipeline newDepthPipeline(const char *name, bool bias, float constant, float clamp) {
        GpuGraphicsPipelineDesc desc;
        desc.name = name;
        desc.layout = layout_;
        desc.vertex = module_;
        desc.fragment = module_;
        desc.vertexEntry = "vsDepth";
        desc.fragmentEntry = "fsDepth";
        desc.cullMode = VK_CULL_MODE_NONE;
        desc.depthFormat = VK_FORMAT_D32_SFLOAT;
        desc.depthTest = true;
        desc.depthWrite = true;
        desc.depthBias = bias;
        desc.depthBiasConstant = constant;
        desc.depthBiasClamp = clamp;
        std::string message;
        const VkPipeline pipeline = gpu_.createGraphicsPipeline(desc, message);
        if (pipeline == VK_NULL_HANDLE) {
            fail(message);
        } else {
            pipelines_.push_back(pipeline);
        }
        return pipeline;
    }

    VkBuffer vkBuffer(GpuBufferHandle handle) {
        std::lock_guard lock(gpu_.resourceMutex);
        return gpu_.buffers.get(handle)->buffer;
    }
    VkImage vkImage(GpuImageHandle handle) {
        std::lock_guard lock(gpu_.resourceMutex);
        return gpu_.images.get(handle)->image;
    }
    // The CPU-visible bytes of a readback buffer, after making the GPU's writes visible to the host.
    const void *readBack(GpuBufferHandle handle) {
        std::lock_guard lock(gpu_.resourceMutex);
        const GpuBufferData *data = gpu_.buffers.get(handle);
        vmaInvalidateAllocation(gpu_.allocator, data->allocation, 0, VK_WHOLE_SIZE);
        return data->mapped;
    }

    void writeBuffer(VkDescriptorSet set, uint32_t binding, GpuBufferHandle buffer) {
        const VkDescriptorBufferInfo info{vkBuffer(buffer), 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = set;
        write.dstBinding = binding;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &info;
        vkUpdateDescriptorSets(gpu_.device.device, 1, &write, 0, nullptr);
    }
    void writeImage(VkDescriptorSet set, uint32_t binding, VkDescriptorType type, VkImageView view) {
        const VkDescriptorImageInfo info{VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = set;
        write.dstBinding = binding;
        write.descriptorCount = 1;
        write.descriptorType = type;
        write.pImageInfo = &info;
        vkUpdateDescriptorSets(gpu_.device.device, 1, &write, 0, nullptr);
    }
    void writeSampler(VkDescriptorSet set, uint32_t binding, VkSampler sampler) {
        const VkDescriptorImageInfo info{sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = set;
        write.dstBinding = binding;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
        write.pImageInfo = &info;
        vkUpdateDescriptorSets(gpu_.device.device, 1, &write, 0, nullptr);
    }

    // Everything before to everything after, memory included: a probe is about the result, not the tightest barrier.
    static void barrier(VkCommandBuffer commands) {
        VkMemoryBarrier2 memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        memory.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        memory.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
        memory.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_2_HOST_BIT;
        memory.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_HOST_READ_BIT;
        VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dependency.memoryBarrierCount = 1;
        dependency.pMemoryBarriers = &memory;
        vkCmdPipelineBarrier2(commands, &dependency);
    }
    static void transition(VkCommandBuffer commands, VkImage image, VkImageAspectFlags aspect, uint32_t mips, uint32_t layers,
                           VkImageLayout from, VkImageLayout to) {
        VkImageMemoryBarrier2 imageBarrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        imageBarrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        imageBarrier.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
        imageBarrier.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        imageBarrier.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        imageBarrier.oldLayout = from;
        imageBarrier.newLayout = to;
        imageBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        imageBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        imageBarrier.image = image;
        imageBarrier.subresourceRange = {aspect, 0, mips, 0, layers};
        VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dependency.imageMemoryBarrierCount = 1;
        dependency.pImageMemoryBarriers = &imageBarrier;
        vkCmdPipelineBarrier2(commands, &dependency);
    }
    void dispatch(VkCommandBuffer commands, VkPipeline pipeline, VkDescriptorSet set, const ProbePush &push, uint32_t x, uint32_t y, uint32_t z) {
        vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &set, 0, nullptr);
        vkCmdPushConstants(commands, layout_, PUSH_STAGES, 0, sizeof(push), &push);
        vkCmdDispatch(commands, x, y, z);
    }
    bool submit(const std::function<void(VkCommandBuffer)> &record) {
        std::string message;
        if (!gpu_.submitOneShot(record, message)) {
            return fail(message);
        }
        return true;
    }

    GpuDevice &device_;
    GpuDevice::Impl &gpu_;
    std::string *error_;
    VkShaderModule module_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    std::vector<VkPipeline> pipelines_;
    std::vector<VkImageView> views_;
    std::vector<VkSampler> samplers_;
    std::vector<GpuBufferHandle> buffers_;
    std::vector<GpuImageHandle> images_;
};

} // namespace

bool gpuProbeComputeBuffer(GpuDevice &device, std::span<const uint8_t> spirv, uint32_t count, std::vector<uint32_t> *out, std::string *error) {
    STOK_PROFILE_ZONE("gpu probe compute buffer");
    Probe probe(device, error);
    if (!probe.init(spirv)) {
        return false;
    }
    const GpuBufferHandle buffer = probe.newBuffer(static_cast<uint64_t>(count) * 4, GpuBufferUsage::Storage, "probe.buffer");
    const VkPipeline pipeline = probe.newComputePipeline("csBuffer");
    if (buffer.isNull() || pipeline == VK_NULL_HANDLE) {
        return false;
    }
    const VkDescriptorSet set = probe.newSet();
    probe.writeBuffer(set, BIND_BUF_OUT, buffer);
    ProbePush push{};
    push.ints[2] = count;
    if (!probe.submit([&](VkCommandBuffer commands) {
            probe.dispatch(commands, pipeline, set, push, (count + 63) / 64, 1, 1);
            Probe::barrier(commands);
        })) {
        return false;
    }
    const uint32_t *words = static_cast<const uint32_t *>(probe.readBack(buffer));
    out->assign(words, words + count);
    return true;
}

bool gpuProbeComputeImage(GpuDevice &device, std::span<const uint8_t> spirv, uint32_t size, std::vector<float> *out, std::string *error) {
    STOK_PROFILE_ZONE("gpu probe compute image");
    Probe probe(device, error);
    if (!probe.init(spirv)) {
        return false;
    }
    GpuImageDesc imageDesc;
    imageDesc.width = imageDesc.height = size;
    imageDesc.format = GpuFormat::R32Float;
    imageDesc.usage = GpuImageUsage::Storage | GpuImageUsage::TransferSrc;
    imageDesc.name = "probe.image";
    const GpuImageHandle image = probe.newImage(imageDesc);
    const GpuBufferHandle buffer = probe.newBuffer(static_cast<uint64_t>(size) * size * 4, GpuBufferUsage::TransferDst, "probe.image.readback");
    const VkPipeline pipeline = probe.newComputePipeline("csImage");
    if (image.isNull() || buffer.isNull() || pipeline == VK_NULL_HANDLE) {
        return false;
    }
    GpuImageViewDesc viewDesc;
    viewDesc.name = "probe.image.view";
    const VkImageView view = probe.newView(image, viewDesc);
    if (view == VK_NULL_HANDLE) {
        return false;
    }
    const VkDescriptorSet set = probe.newSet();
    probe.writeImage(set, BIND_IMG_OUT, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, view);
    ProbePush push{};
    push.ints[2] = size;
    const VkImage vkImage = probe.vkImage(image);
    const VkBuffer vkBuffer = probe.vkBuffer(buffer);
    if (!probe.submit([&](VkCommandBuffer commands) {
            Probe::transition(commands, vkImage, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
            probe.dispatch(commands, pipeline, set, push, (size + 7) / 8, (size + 7) / 8, 1);
            Probe::transition(commands, vkImage, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            const VkBufferImageCopy region{0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {size, size, 1}};
            vkCmdCopyImageToBuffer(commands, vkImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, vkBuffer, 1, &region);
            Probe::barrier(commands);
        })) {
        return false;
    }
    const float *texels = static_cast<const float *>(probe.readBack(buffer));
    out->assign(texels, texels + static_cast<size_t>(size) * size);
    return true;
}

bool gpuProbeCube(GpuDevice &device, std::span<const uint8_t> spirv, GpuProbeCubeResult *out, std::string *error) {
    STOK_PROFILE_ZONE("gpu probe cube");
    Probe probe(device, error);
    if (!probe.init(spirv)) {
        return false;
    }
    constexpr uint32_t SIZE = 8;
    GpuImageDesc cubeDesc;
    cubeDesc.width = cubeDesc.height = SIZE;
    cubeDesc.mipLevels = 2;
    cubeDesc.format = GpuFormat::Rgba32Float;
    cubeDesc.usage = GpuImageUsage::Storage | GpuImageUsage::Sampled;
    cubeDesc.name = "probe.cube";
    cubeDesc.layers = 6;
    cubeDesc.cube = true;
    const GpuImageHandle cube = probe.newImage(cubeDesc);
    const GpuBufferHandle samples0 = probe.newBuffer(6 * 16, GpuBufferUsage::Storage, "probe.cube.samples0");
    const GpuBufferHandle samples1 = probe.newBuffer(6 * 16, GpuBufferUsage::Storage, "probe.cube.samples1");
    const VkPipeline faceSingle = probe.newComputePipeline("csFaceSingle");
    const VkPipeline faceArray = probe.newComputePipeline("csFaceArray");
    const VkPipeline sampleCube = probe.newComputePipeline("csSampleCube");
    if (cube.isNull() || samples0.isNull() || samples1.isNull() || faceSingle == VK_NULL_HANDLE || faceArray == VK_NULL_HANDLE ||
        sampleCube == VK_NULL_HANDLE) {
        return false;
    }

    // faces 0 to 2: one single-layer 2D view each
    VkDescriptorSet singleSets[3];
    for (uint32_t face = 0; face < 3; ++face) {
        GpuImageViewDesc faceView;
        faceView.baseLayer = face;
        faceView.name = std::format("probe.cube.face{}", face);
        const VkImageView view = probe.newView(cube, faceView);
        if (view == VK_NULL_HANDLE) {
            return false;
        }
        singleSets[face] = probe.newSet();
        probe.writeImage(singleSets[face], BIND_FACE_SINGLE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, view);
    }
    // faces 3 to 5: one 2D array view; mip 1 of all faces: another; the cube view sees both mips
    GpuImageViewDesc array34Desc;
    array34Desc.kind = GpuViewKind::Image2DArray;
    array34Desc.baseLayer = 3;
    array34Desc.layerCount = 3;
    array34Desc.name = "probe.cube.faces345";
    GpuImageViewDesc mip1Desc;
    mip1Desc.kind = GpuViewKind::Image2DArray;
    mip1Desc.baseMip = 1;
    mip1Desc.layerCount = 6;
    mip1Desc.name = "probe.cube.mip1";
    GpuImageViewDesc cubeViewDesc;
    cubeViewDesc.kind = GpuViewKind::Cube;
    cubeViewDesc.mipCount = 2;
    cubeViewDesc.layerCount = 6;
    cubeViewDesc.name = "probe.cube.view";
    const VkImageView array34 = probe.newView(cube, array34Desc);
    const VkImageView arrayMip1 = probe.newView(cube, mip1Desc);
    const VkImageView cubeView = probe.newView(cube, cubeViewDesc);
    GpuSamplerDesc samplerDesc;
    samplerDesc.filter = VK_FILTER_LINEAR;
    samplerDesc.mipmap = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    samplerDesc.name = "probe.cube.sampler";
    const VkSampler sampler = probe.newSampler(samplerDesc);
    if (array34 == VK_NULL_HANDLE || arrayMip1 == VK_NULL_HANDLE || cubeView == VK_NULL_HANDLE || sampler == VK_NULL_HANDLE) {
        return false;
    }
    const VkDescriptorSet array34Set = probe.newSet();
    probe.writeImage(array34Set, BIND_FACE_ARRAY, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, array34);
    const VkDescriptorSet mip1Set = probe.newSet();
    probe.writeImage(mip1Set, BIND_FACE_ARRAY, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, arrayMip1);
    const VkDescriptorSet sampleSets[2] = {probe.newSet(), probe.newSet()};
    const GpuBufferHandle sampleBuffers[2] = {samples0, samples1};
    for (int i = 0; i < 2; ++i) {
        probe.writeImage(sampleSets[i], BIND_CUBE, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, cubeView);
        probe.writeSampler(sampleSets[i], BIND_CUBE_SAMPLER, sampler);
        probe.writeBuffer(sampleSets[i], BIND_CUBE_OUT, sampleBuffers[i]);
    }

    const VkImage vkImage = probe.vkImage(cube);
    if (!probe.submit([&](VkCommandBuffer commands) {
            Probe::transition(commands, vkImage, VK_IMAGE_ASPECT_COLOR_BIT, 2, 6, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
            for (uint32_t face = 0; face < 3; ++face) {
                ProbePush push{};
                push.ints[0] = face;
                push.ints[2] = SIZE;
                push.floats[0] = 10.0f + static_cast<float>(face);
                probe.dispatch(commands, faceSingle, singleSets[face], push, 1, 1, 1);
            }
            ProbePush push{};
            push.ints[0] = 3;
            push.ints[2] = SIZE;
            push.floats[0] = 13.0f;
            probe.dispatch(commands, faceArray, array34Set, push, 1, 1, 3);
            push = {};
            push.ints[2] = SIZE / 2;
            push.floats[0] = 50.0f;
            probe.dispatch(commands, faceArray, mip1Set, push, 1, 1, 6);
            Probe::barrier(commands);
            for (uint32_t mip = 0; mip < 2; ++mip) {
                push = {};
                push.ints[1] = mip;
                probe.dispatch(commands, sampleCube, sampleSets[mip], push, 1, 1, 1);
            }
            Probe::barrier(commands);
        })) {
        return false;
    }
    std::memcpy(out->mip0, probe.readBack(samples0), sizeof(out->mip0));
    std::memcpy(out->mip1, probe.readBack(samples1), sizeof(out->mip1));
    return true;
}

bool gpuProbeDepth(GpuDevice &device, std::span<const uint8_t> spirv, float biasConstant, float biasClamp, float referenceLow,
                   float referenceHigh, GpuProbeDepthResult *out, std::string *error) {
    STOK_PROFILE_ZONE("gpu probe depth");
    Probe probe(device, error);
    if (!probe.init(spirv)) {
        return false;
    }
    constexpr uint32_t SIZE = 16;
    GpuImageHandle depth[3];
    GpuBufferHandle readback[3];
    VkImageView depthViews[3];
    const char *names[3] = {"probe.depth.plain", "probe.depth.biased", "probe.depth.clamped"};
    for (int i = 0; i < 3; ++i) {
        GpuImageDesc depthDesc;
        depthDesc.width = depthDesc.height = SIZE;
        depthDesc.format = GpuFormat::Depth32Float;
        depthDesc.usage = GpuImageUsage::DepthTarget | GpuImageUsage::Sampled | GpuImageUsage::TransferSrc;
        depthDesc.name = names[i];
        depth[i] = probe.newImage(depthDesc);
        readback[i] = probe.newBuffer(SIZE * SIZE * 4, GpuBufferUsage::TransferDst, names[i]);
        if (depth[i].isNull() || readback[i].isNull()) {
            return false;
        }
        GpuImageViewDesc viewDesc;
        viewDesc.name = std::string(names[i]) + ".view";
        depthViews[i] = probe.newView(depth[i], viewDesc);
        if (depthViews[i] == VK_NULL_HANDLE) {
            return false;
        }
    }
    const VkPipeline pipelines[3] = {probe.newDepthPipeline("probe.depth.plain", false, 0.0f, 0.0f),
                                     probe.newDepthPipeline("probe.depth.biased", true, biasConstant, 0.0f),
                                     probe.newDepthPipeline("probe.depth.clamped", true, biasConstant, biasClamp)};
    const VkPipeline compare = probe.newComputePipeline("csCompare");
    const GpuBufferHandle compareOut = probe.newBuffer(2 * 4, GpuBufferUsage::Storage, "probe.depth.compare");
    GpuSamplerDesc samplerDesc;
    samplerDesc.filter = VK_FILTER_NEAREST;
    samplerDesc.mipmap = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    samplerDesc.compare = true;
    samplerDesc.compareOp = VK_COMPARE_OP_GREATER_OR_EQUAL;
    samplerDesc.name = "probe.depth.sampler";
    const VkSampler sampler = probe.newSampler(samplerDesc);
    for (const VkPipeline pipeline : pipelines) {
        if (pipeline == VK_NULL_HANDLE) {
            return false;
        }
    }
    if (compare == VK_NULL_HANDLE || compareOut.isNull() || sampler == VK_NULL_HANDLE) {
        return false;
    }
    const VkDescriptorSet set = probe.newSet();
    probe.writeImage(set, BIND_DEPTH, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, depthViews[0]);
    probe.writeSampler(set, BIND_DEPTH_SAMPLER, sampler);
    probe.writeBuffer(set, BIND_COMPARE_OUT, compareOut);

    if (!probe.submit([&](VkCommandBuffer commands) {
            for (int i = 0; i < 3; ++i) {
                const VkImage image = probe.vkImage(depth[i]);
                Probe::transition(commands, image, VK_IMAGE_ASPECT_DEPTH_BIT, 1, 1, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL);
                VkRenderingAttachmentInfo attachment{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
                attachment.imageView = depthViews[i];
                attachment.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
                attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
                attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
                attachment.clearValue.depthStencil = {0.0f, 0}; // reversed-Z: far is 0
                VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
                rendering.renderArea = {{0, 0}, {SIZE, SIZE}};
                rendering.layerCount = 1;
                rendering.pDepthAttachment = &attachment;
                vkCmdBeginRendering(commands, &rendering);
                const VkViewport viewport{0, 0, static_cast<float>(SIZE), static_cast<float>(SIZE), 0.0f, 1.0f};
                const VkRect2D scissor{{0, 0}, {SIZE, SIZE}};
                vkCmdSetViewport(commands, 0, 1, &viewport);
                vkCmdSetScissor(commands, 0, 1, &scissor);
                vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelines[i]);
                ProbePush push{};
                push.floats[0] = 0.5f;
                vkCmdPushConstants(commands, probe.layout_, PUSH_STAGES, 0, sizeof(push), &push);
                vkCmdDraw(commands, 3, 1, 0, 0);
                vkCmdEndRendering(commands);
                Probe::transition(commands, image, VK_IMAGE_ASPECT_DEPTH_BIT, 1, 1, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
                const VkBufferImageCopy region{0, 0, 0, {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1}, {0, 0, 0}, {SIZE, SIZE, 1}};
                vkCmdCopyImageToBuffer(commands, image, VK_IMAGE_LAYOUT_GENERAL, probe.vkBuffer(readback[i]), 1, &region);
            }
            Probe::barrier(commands);
            ProbePush push{};
            push.floats[1] = referenceLow;
            push.floats[2] = referenceHigh;
            probe.dispatch(commands, compare, set, push, 1, 1, 1);
            Probe::barrier(commands);
        })) {
        return false;
    }
    float *const results[3] = {&out->plain, &out->biased, &out->clamped};
    for (int i = 0; i < 3; ++i) {
        const float *texels = static_cast<const float *>(probe.readBack(readback[i]));
        *results[i] = texels[(SIZE / 2) * SIZE + SIZE / 2];
    }
    const float *compared = static_cast<const float *>(probe.readBack(compareOut));
    out->compareLow = compared[0];
    out->compareHigh = compared[1];
    return true;
}

} // namespace stok
