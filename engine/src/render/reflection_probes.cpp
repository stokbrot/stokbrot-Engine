#include "render/reflection_probes.hpp"

#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/vfs.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <limits>
#include <optional>

STOK_DEFINE_LOG_CATEGORY(ProbesLog, "probes")

namespace stok {

namespace {

// What shaders/ibl.slang reads from the push constants (64 bytes), the same record as the environment's
struct IblPush {
    float params[4]; // x: roughness
    float sun[4];
    float color[4];
    uint32_t ints[4]; // x: size of the target, y: source lod, z: sample count
};
static_assert(sizeof(IblPush) == 64);

bool failWith(std::string *error, const std::string &message) {
    if (error != nullptr) {
        *error = message;
    }
    return false;
}

uint16_t floatToHalf(float value) {
    if (!(value > 0.0f)) {
        return 0; // negative values, zero and NaN: radiance is never negative
    }
    value = std::min(value, 65504.0f);
    uint32_t bits;
    std::memcpy(&bits, &value, sizeof(bits));
    const int exponent = static_cast<int>((bits >> 23) & 0xFF) - 127 + 15;
    uint32_t mantissa = bits & 0x7FFFFF;
    if (exponent <= 0) {
        if (exponent < -10) {
            return 0;
        }
        mantissa |= 0x800000;
        const int shift = 14 - exponent;
        return static_cast<uint16_t>((mantissa >> shift) + ((mantissa >> (shift - 1)) & 1u));
    }
    uint32_t half = (static_cast<uint32_t>(exponent) << 10) | (mantissa >> 13);
    if ((mantissa & 0x1000) != 0) {
        ++half; // round to nearest; may carry into the exponent, which is the right result
    }
    return static_cast<uint16_t>(std::min<uint32_t>(half, 0x7BFF));
}

float halfToFloat(uint16_t h) {
    const uint32_t sign = (h >> 15) & 1u;
    const uint32_t exponent = (h >> 10) & 0x1Fu;
    const uint32_t mantissa = h & 0x3FFu;
    float value;
    if (exponent == 0) {
        value = std::ldexp(static_cast<float>(mantissa), -24);
    } else if (exponent == 31) {
        value = mantissa == 0 ? std::numeric_limits<float>::infinity() : std::numeric_limits<float>::quiet_NaN();
    } else {
        value = std::ldexp(static_cast<float>(mantissa | 0x400u), static_cast<int>(exponent) - 25);
    }
    return sign != 0 ? -value : value;
}

void computeBarrier(VkCommandBuffer commands) {
    VkMemoryBarrier2 memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    memory.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    memory.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    memory.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    memory.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.memoryBarrierCount = 1;
    dependency.pMemoryBarriers = &memory;
    vkCmdPipelineBarrier2(commands, &dependency);
}

void imageBarrier(VkCommandBuffer commands, VkImage image, VkImageLayout from, VkImageLayout to, VkPipelineStageFlags2 srcStage,
                  VkAccessFlags2 srcAccess, VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess, uint32_t mips, uint32_t layers) {
    VkImageMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    barrier.srcStageMask = srcStage;
    barrier.srcAccessMask = srcAccess;
    barrier.dstStageMask = dstStage;
    barrier.dstAccessMask = dstAccess;
    barrier.oldLayout = from;
    barrier.newLayout = to;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, mips, 0, layers};
    VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.imageMemoryBarrierCount = 1;
    dependency.pImageMemoryBarriers = &barrier;
    vkCmdPipelineBarrier2(commands, &dependency);
}

uint32_t mipCountOf(uint32_t size) {
    uint32_t mips = 1;
    while ((size >> mips) != 0) {
        ++mips;
    }
    return mips;
}

} // namespace

VkImageView ReflectionProbes::view(GpuImageHandle image, GpuViewKind kind, uint32_t baseMip, uint32_t mips, uint32_t baseLayer, uint32_t layers,
                                   const std::string &name, std::vector<VkImageView> *into, std::string *error) {
    GpuImageViewDesc desc;
    desc.kind = kind;
    desc.baseMip = baseMip;
    desc.mipCount = mips;
    desc.baseLayer = baseLayer;
    desc.layerCount = layers;
    desc.name = name;
    std::string message;
    const VkImageView result = gpuInternal(*device_).createImageView(image, desc, message);
    if (result == VK_NULL_HANDLE) {
        failWith(error, message);
        return VK_NULL_HANDLE;
    }
    into->push_back(result);
    return result;
}

void ReflectionProbes::writeSet(VkDescriptorSet set, VkImageView storage, VkImageView sampledCube) {
    VkDevice vk = gpuInternal(*device_).device.device;
    VkDescriptorImageInfo infos[3]{};
    VkWriteDescriptorSet writes[3]{};
    infos[0] = {VK_NULL_HANDLE, storage, VK_IMAGE_LAYOUT_GENERAL};
    infos[1] = {VK_NULL_HANDLE, sampledCube, VK_IMAGE_LAYOUT_GENERAL};
    infos[2] = {sampler_, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
    const VkDescriptorType types[3] = {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLER};
    for (uint32_t i = 0; i < 3; ++i) {
        writes[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        writes[i].dstSet = set;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = types[i];
        writes[i].pImageInfo = &infos[i];
    }
    vkUpdateDescriptorSets(vk, 3, writes, 0, nullptr);
}

bool ReflectionProbes::ensure(GpuDevice &device, Vfs &vfs, std::string *error) {
    if (device_ != nullptr) {
        return true;
    }
    STOK_PROFILE_ZONE("create reflection probes");
    device_ = &device;
    GpuDevice::Impl &gpu = gpuInternal(device);
    VkDevice vk = gpu.device.device;
    const auto fail = [&](const std::string &message) {
        destroy();
        return failWith(error, message);
    };

    std::string readError;
    const std::optional<std::vector<uint8_t>> spirv = vfs.readFile("engine://shaders/ibl.spv", &readError);
    if (!spirv) {
        return fail(std::format("cannot load shader engine://shaders/ibl.spv: {}", readError));
    }
    std::string message;
    module_ = gpu.createShaderModule(spirv->data(), spirv->size(), "ibl.spv", message);
    if (module_ == VK_NULL_HANDLE) {
        return fail(message);
    }

    GpuImageDesc desc;
    desc.width = desc.height = SIZE;
    desc.mipLevels = SPECULAR_MIPS;
    desc.layers = MAX_PROBES * 6;
    desc.cube = true;
    desc.format = GpuFormat::Rgba16Float;
    desc.usage = GpuImageUsage::Storage | GpuImageUsage::Sampled | GpuImageUsage::TransferSrc;
    desc.tag = GpuMemoryTag::RenderTarget;
    desc.name = "renderer.reflection_probes";
    std::string imageError;
    array_ = device.createImage(desc, &imageError);
    if (array_.isNull()) {
        return fail(std::format("cannot create the reflection probe array: {}", imageError));
    }
    {
        std::lock_guard lock(gpu.resourceMutex);
        arrayImage_ = gpu.images.get(array_)->image;
    }
    uint64_t texels = 0;
    for (uint32_t mip = 0; mip < SPECULAR_MIPS; ++mip) {
        texels += static_cast<uint64_t>(std::max(SIZE >> mip, 1u)) * std::max(SIZE >> mip, 1u);
    }
    bytes_ = texels * MAX_PROBES * 6 * 8;

    std::string viewError;
    arrayCube_ = view(array_, GpuViewKind::CubeArray, 0, SPECULAR_MIPS, 0, MAX_PROBES * 6, "probes.array.cube", &views_, &viewError);
    if (arrayCube_ == VK_NULL_HANDLE) {
        return fail(viewError);
    }
    for (uint32_t slot = 0; slot < MAX_PROBES; ++slot) {
        for (uint32_t mip = 0; mip < SPECULAR_MIPS; ++mip) {
            arrayStorage_[slot][mip] =
                view(array_, GpuViewKind::Image2DArray, mip, 1, slot * 6, 6, std::format("probes.storage{}.{}", slot, mip), &views_, &viewError);
            if (arrayStorage_[slot][mip] == VK_NULL_HANDLE) {
                return fail(viewError);
            }
        }
    }

    GpuSamplerDesc samplerDesc;
    samplerDesc.filter = VK_FILTER_LINEAR;
    samplerDesc.mipmap = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    samplerDesc.address = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerDesc.name = "sampler.reflection_probes";
    sampler_ = gpu.createSampler(samplerDesc, message);
    if (sampler_ == VK_NULL_HANDLE) {
        return fail(message);
    }

    // the compute set is the environment's: 0 storage image (the target), 1 source cube, 2 sampler, 3 unused here
    VkDescriptorSetLayoutBinding bindings[4]{};
    const VkDescriptorType types[4] = {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLER,
                                       VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE};
    VkDescriptorBindingFlags bindingFlags[4];
    for (uint32_t i = 0; i < 4; ++i) {
        bindings[i].binding = i;
        bindings[i].descriptorType = types[i];
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        bindingFlags[i] = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT;
    }
    VkDescriptorSetLayoutBindingFlagsCreateInfo flags{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
    flags.bindingCount = 4;
    flags.pBindingFlags = bindingFlags;
    VkDescriptorSetLayoutCreateInfo setInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    setInfo.pNext = &flags;
    setInfo.bindingCount = 4;
    setInfo.pBindings = bindings;
    if (vkCreateDescriptorSetLayout(vk, &setInfo, nullptr, &setLayout_) != VK_SUCCESS) {
        return fail("cannot create the reflection probe descriptor set layout");
    }
    const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(IblPush)};
    VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layoutInfo.setLayoutCount = 1;
    layoutInfo.pSetLayouts = &setLayout_;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &range;
    if (vkCreatePipelineLayout(vk, &layoutInfo, nullptr, &layout_) != VK_SUCCESS) {
        return fail("cannot create the reflection probe pipeline layout");
    }
    constexpr uint32_t SET_COUNT = 10 + SPECULAR_MIPS;
    const VkDescriptorPoolSize poolSizes[] = {{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, SET_COUNT}, {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 2 * SET_COUNT},
                                              {VK_DESCRIPTOR_TYPE_SAMPLER, SET_COUNT}};
    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.maxSets = SET_COUNT;
    poolInfo.poolSizeCount = 3;
    poolInfo.pPoolSizes = poolSizes;
    if (vkCreateDescriptorPool(vk, &poolInfo, nullptr, &pool_) != VK_SUCCESS) {
        return fail("cannot create the reflection probe descriptor pool");
    }
    const auto newSet = [&](const char *name, VkDescriptorSet *out) {
        VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        allocate.descriptorPool = pool_;
        allocate.descriptorSetCount = 1;
        allocate.pSetLayouts = &setLayout_;
        if (vkAllocateDescriptorSets(vk, &allocate, out) != VK_SUCCESS) {
            return false;
        }
        gpu.setObjectName(VK_OBJECT_TYPE_DESCRIPTOR_SET, reinterpret_cast<uint64_t>(*out), name);
        return true;
    };
    for (VkDescriptorSet &set : downsampleSets_) {
        if (!newSet("probes.downsampleSet", &set)) {
            return fail("cannot allocate the reflection probe descriptor sets");
        }
    }
    for (VkDescriptorSet &set : specularSets_) {
        if (!newSet("probes.specularSet", &set)) {
            return fail("cannot allocate the reflection probe descriptor sets");
        }
    }
    downsamplePipeline_ = gpu.createComputePipeline(layout_, module_, "csDownsample", "pipeline.probes_downsample", message);
    specularPipeline_ = gpu.createComputePipeline(layout_, module_, "csSpecular", "pipeline.probes_specular", message);
    if (downsamplePipeline_ == VK_NULL_HANDLE || specularPipeline_ == VK_NULL_HANDLE) {
        return fail(message.empty() ? "cannot create the reflection probe compute pipelines" : message);
    }
    // the whole array goes to GENERAL once and stays there
    const bool submitted = gpu.submitOneShot(
        [&](VkCommandBuffer commands) {
            imageBarrier(commands, arrayImage_, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_NONE, 0,
                         VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT, SPECULAR_MIPS, MAX_PROBES * 6);
        },
        message);
    if (!submitted) {
        return fail(message);
    }
    STOK_LOG_INFO(ProbesLog, "reflection probe array: {} probes of {} ({} mips), {:.1f} MiB", MAX_PROBES, SIZE, SPECULAR_MIPS,
                  static_cast<double>(bytes_) / (1024.0 * 1024.0));
    return true;
}

void ReflectionProbes::destroyScratch() {
    if (device_ == nullptr) {
        return;
    }
    VkDevice vk = gpuInternal(*device_).device.device;
    for (const VkImageView v : scratchViews_) {
        vkDestroyImageView(vk, v, nullptr);
    }
    scratchViews_.clear();
    std::fill(std::begin(scratchStorage_), std::end(scratchStorage_), VkImageView(VK_NULL_HANDLE));
    std::fill(std::begin(scratchLevelCube_), std::end(scratchLevelCube_), VkImageView(VK_NULL_HANDLE));
    scratchCube_ = VK_NULL_HANDLE;
    if (!scratch_.isNull()) {
        device_->destroyImage(scratch_);
        scratch_ = {};
    }
    scratchImage_ = VK_NULL_HANDLE;
    scratchSize_ = scratchMips_ = 0;
}

bool ReflectionProbes::makeScratch(uint32_t size, std::string *error) {
    if (scratchSize_ == size) {
        return true;
    }
    destroyScratch();
    GpuImageDesc desc;
    desc.width = desc.height = size;
    desc.mipLevels = mipCountOf(size);
    desc.layers = 6;
    desc.cube = true;
    desc.format = GpuFormat::Rgba16Float;
    desc.usage = GpuImageUsage::Storage | GpuImageUsage::Sampled | GpuImageUsage::TransferDst;
    desc.tag = GpuMemoryTag::RenderTarget;
    desc.name = "renderer.reflection_probe_scratch";
    scratch_ = device_->createImage(desc, error);
    if (scratch_.isNull()) {
        return false;
    }
    {
        GpuDevice::Impl &gpu = gpuInternal(*device_);
        std::lock_guard lock(gpu.resourceMutex);
        scratchImage_ = gpu.images.get(scratch_)->image;
    }
    scratchMips_ = desc.mipLevels;
    scratchSize_ = size;
    for (uint32_t level = 0; level < scratchMips_; ++level) {
        scratchStorage_[level] =
            view(scratch_, GpuViewKind::Image2DArray, level, 1, 0, 6, std::format("probes.scratch.storage{}", level), &scratchViews_, error);
        scratchLevelCube_[level] =
            view(scratch_, GpuViewKind::Cube, level, 1, 0, 6, std::format("probes.scratch.level{}", level), &scratchViews_, error);
        if (scratchStorage_[level] == VK_NULL_HANDLE || scratchLevelCube_[level] == VK_NULL_HANDLE) {
            return false;
        }
    }
    scratchCube_ = view(scratch_, GpuViewKind::Cube, 0, scratchMips_, 0, 6, "probes.scratch.cube", &scratchViews_, error);
    return scratchCube_ != VK_NULL_HANDLE;
}

bool ReflectionProbes::bake(uint32_t slot, uint32_t size, const std::vector<float> *faces[6], std::string *error) {
    STOK_PROFILE_ZONE("bake reflection probe");
    if (device_ == nullptr || slot >= MAX_PROBES) {
        return failWith(error, "the reflection probes are not created or the slot is out of range");
    }
    size = std::clamp(size, MIN_FACE, MAX_FACE);
    const size_t faceTexels = static_cast<size_t>(size) * size;
    for (int face = 0; face < 6; ++face) {
        if (faces[face] == nullptr || faces[face]->size() != faceTexels * 4) {
            return failWith(error, "a probe face does not hold size x size RGBA floats");
        }
    }
    if (!makeScratch(size, error)) {
        return false;
    }
    GpuDevice::Impl &gpu = gpuInternal(*device_);

    // the faces as half floats, mirrored left to right (the render looks along the cube axis with the camera's right-handed frame, the cube map's
    // texel x runs the other way)
    std::vector<uint16_t> halves(faceTexels * 4 * 6);
    for (int face = 0; face < 6; ++face) {
        const std::vector<float> &source = *faces[face];
        uint16_t *out = halves.data() + static_cast<size_t>(face) * faceTexels * 4;
        for (uint32_t y = 0; y < size; ++y) {
            for (uint32_t x = 0; x < size; ++x) {
                const float *in = source.data() + (static_cast<size_t>(y) * size + (size - 1 - x)) * 4;
                uint16_t *o = out + (static_cast<size_t>(y) * size + x) * 4;
                o[0] = floatToHalf(in[0]);
                o[1] = floatToHalf(in[1]);
                o[2] = floatToHalf(in[2]);
                o[3] = floatToHalf(1.0f);
            }
        }
    }
    GpuBufferDesc stagingDesc;
    stagingDesc.size = halves.size() * sizeof(uint16_t);
    stagingDesc.usage = GpuBufferUsage::TransferSrc;
    stagingDesc.location = GpuMemoryLocation::Upload;
    stagingDesc.tag = GpuMemoryTag::Staging;
    stagingDesc.name = "probes.staging";
    const GpuBufferHandle staging = device_->createBuffer(stagingDesc, error);
    if (staging.isNull()) {
        return false;
    }
    VkBuffer stagingBuffer = VK_NULL_HANDLE;
    {
        std::lock_guard lock(gpu.resourceMutex);
        const GpuBufferData *data = gpu.buffers.get(staging);
        stagingBuffer = data->buffer;
        std::memcpy(data->mapped, halves.data(), halves.size() * sizeof(uint16_t));
        vmaFlushAllocation(gpu.allocator, data->allocation, 0, VK_WHOLE_SIZE);
    }

    // the descriptor sets: level i + 1 of the scratch cube from level i, then the slot's mips from the whole scratch cube
    for (uint32_t i = 0; i + 1 < scratchMips_; ++i) {
        writeSet(downsampleSets_[i], scratchStorage_[i + 1], scratchLevelCube_[i]);
    }
    for (uint32_t mip = 0; mip < SPECULAR_MIPS; ++mip) {
        writeSet(specularSets_[mip], arrayStorage_[slot][mip], scratchCube_);
    }
    std::string message;
    const bool submitted = gpu.submitOneShot(
        [&](VkCommandBuffer commands) {
            imageBarrier(commands, scratchImage_, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_NONE, 0,
                         VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, scratchMips_, 6);
            VkBufferImageCopy region{};
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 6};
            region.imageExtent = {size, size, 1};
            vkCmdCopyBufferToImage(commands, stagingBuffer, scratchImage_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
            imageBarrier(commands, scratchImage_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_COPY_BIT,
                         VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                         VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, scratchMips_, 6);
            const auto dispatch = [&](VkPipeline pipeline, VkDescriptorSet set, const IblPush &push, uint32_t side) {
                vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
                vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &set, 0, nullptr);
                vkCmdPushConstants(commands, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
                vkCmdDispatch(commands, (side + 7) / 8, (side + 7) / 8, 6);
                computeBarrier(commands);
            };
            for (uint32_t level = 0; level + 1 < scratchMips_; ++level) {
                IblPush down{};
                down.ints[0] = std::max(size >> (level + 1), 1u);
                down.ints[1] = level;
                dispatch(downsamplePipeline_, downsampleSets_[level], down, down.ints[0]);
            }
            for (uint32_t mip = 0; mip < SPECULAR_MIPS; ++mip) {
                IblPush specular{};
                specular.params[0] = static_cast<float>(mip) / static_cast<float>(SPECULAR_MIPS - 1);
                specular.ints[0] = std::max(SIZE >> mip, 1u);
                specular.ints[2] = SPECULAR_SAMPLES;
                dispatch(specularPipeline_, specularSets_[mip], specular, specular.ints[0]);
            }
            // the lit shader samples the array in a later submit; this barrier makes the writes visible to it
            VkMemoryBarrier2 memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
            memory.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
            memory.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
            memory.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            memory.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT;
            VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            dependency.memoryBarrierCount = 1;
            dependency.pMemoryBarriers = &memory;
            vkCmdPipelineBarrier2(commands, &dependency);
        },
        message);
    device_->destroyBuffer(staging);
    if (!submitted) {
        return failWith(error, message);
    }
    return true;
}

bool ReflectionProbes::readMap(uint32_t slot, uint32_t mip, std::vector<float> *rgba, uint32_t *size, std::string *error) {
    if (device_ == nullptr || slot >= MAX_PROBES) {
        return failWith(error, "the reflection probes are not created or the slot is out of range");
    }
    if (mip >= SPECULAR_MIPS) {
        return failWith(error, std::format("the probe map has {} mip levels, not {}", SPECULAR_MIPS, mip + 1));
    }
    const uint32_t side = std::max(SIZE >> mip, 1u);
    const uint64_t texels = static_cast<uint64_t>(side) * side * 6;
    GpuBufferDesc bufferDesc;
    bufferDesc.size = texels * 8;
    bufferDesc.usage = GpuBufferUsage::TransferDst;
    bufferDesc.location = GpuMemoryLocation::Readback;
    bufferDesc.tag = GpuMemoryTag::Readback;
    bufferDesc.name = "probes.readback";
    const GpuBufferHandle buffer = device_->createBuffer(bufferDesc, error);
    if (buffer.isNull()) {
        return false;
    }
    GpuDevice::Impl &gpu = gpuInternal(*device_);
    VkBuffer vkBuffer = VK_NULL_HANDLE;
    {
        std::lock_guard lock(gpu.resourceMutex);
        vkBuffer = gpu.buffers.get(buffer)->buffer;
    }
    device_->waitIdle();
    std::string message;
    const bool submitted = gpu.submitOneShot(
        [&](VkCommandBuffer commands) {
            VkImageMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
            barrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            barrier.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
            barrier.dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
            barrier.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
            barrier.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
            barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.image = arrayImage_;
            barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, mip, 1, slot * 6, 6};
            VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            dependency.imageMemoryBarrierCount = 1;
            dependency.pImageMemoryBarriers = &barrier;
            vkCmdPipelineBarrier2(commands, &dependency);
            VkBufferImageCopy region{};
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip, slot * 6, 6};
            region.imageExtent = {side, side, 1};
            vkCmdCopyImageToBuffer(commands, arrayImage_, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, vkBuffer, 1, &region);
            barrier.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
            barrier.srcAccessMask = 0;
            barrier.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            barrier.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT;
            barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
            vkCmdPipelineBarrier2(commands, &dependency);
        },
        message);
    if (!submitted) {
        device_->destroyBuffer(buffer);
        return failWith(error, message);
    }
    {
        std::lock_guard lock(gpu.resourceMutex);
        const GpuBufferData *data = gpu.buffers.get(buffer);
        vmaInvalidateAllocation(gpu.allocator, data->allocation, 0, VK_WHOLE_SIZE);
        const uint16_t *halves = static_cast<const uint16_t *>(data->mapped);
        rgba->resize(texels * 4);
        for (size_t i = 0; i < rgba->size(); ++i) {
            (*rgba)[i] = halfToFloat(halves[i]);
        }
    }
    device_->destroyBuffer(buffer);
    *size = side;
    return true;
}

void ReflectionProbes::destroy() {
    if (device_ == nullptr) {
        return;
    }
    GpuDevice::Impl &gpu = gpuInternal(*device_);
    VkDevice vk = gpu.device.device;
    destroyScratch();
    for (const VkPipeline pipeline : {downsamplePipeline_, specularPipeline_}) {
        if (pipeline != VK_NULL_HANDLE) {
            vkDestroyPipeline(vk, pipeline, nullptr);
        }
    }
    downsamplePipeline_ = specularPipeline_ = VK_NULL_HANDLE;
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
    if (sampler_ != VK_NULL_HANDLE) {
        vkDestroySampler(vk, sampler_, nullptr);
        sampler_ = VK_NULL_HANDLE;
    }
    if (module_ != VK_NULL_HANDLE) {
        vkDestroyShaderModule(vk, module_, nullptr);
        module_ = VK_NULL_HANDLE;
    }
    for (const VkImageView v : views_) {
        vkDestroyImageView(vk, v, nullptr);
    }
    views_.clear();
    arrayCube_ = VK_NULL_HANDLE;
    if (!array_.isNull()) {
        device_->destroyImage(array_);
        array_ = {};
    }
    device_ = nullptr;
}

} // namespace stok
