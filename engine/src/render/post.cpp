#include "render/post.hpp"

#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/vfs.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <format>
#include <limits>

STOK_DECLARE_LOG_CATEGORY(Render)

namespace stok {

namespace {

// What shaders/post.slang reads from the push constants (112 bytes)
struct PostPush {
    float params[4]; // x: manual exposure, y: bloom strength, z: delta seconds, w: adaptation speed
    uint32_t ints[4]; // x: tonemapper, y: flags (1 bloom, 2 auto exposure), z, w: size of the scene target
    uint32_t more[4]; // x, y: size of the destination, z: 1 = the exposure image was never written
    float grade[4];   // Task 13.2a: x: temperature, y: tint, z: contrast, w: saturation
    float lift[4];    // xyz: lift, w: LUT strength
    float gamma[4];   // xyz: gamma
    float gain[4];    // xyz: gain
};
static_assert(sizeof(PostPush) == 112);

constexpr VkShaderStageFlags PUSH_STAGES = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
constexpr uint32_t BINDING_COUNT = 8;
constexpr uint32_t LUT_STRIP_WIDTH = GRADING_LUT_SIZE * GRADING_LUT_SIZE; // a 32^3 LUT as a strip of 32 slices
constexpr uint32_t GRADE_FLAG = 4u, GRADE_LUT_FLAG = 8u;                 // PostPush::ints[1]

bool failWith(std::string *error, const std::string &message) {
    if (error != nullptr) {
        *error = message;
    }
    return false;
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

uint32_t ceilDiv(uint32_t value, uint32_t by) { return (value + by - 1) / by; }

uint16_t floatToHalf(float value) {
    uint32_t bits;
    std::memcpy(&bits, &value, 4);
    const uint32_t sign = (bits >> 16) & 0x8000u;
    const int32_t exponent = static_cast<int32_t>((bits >> 23) & 0xFFu) - 127 + 15;
    uint32_t mantissa = bits & 0x7FFFFFu;
    if (exponent <= 0) {
        if (exponent < -10) {
            return static_cast<uint16_t>(sign);
        }
        mantissa = (mantissa | 0x800000u) >> (1 - exponent);
        return static_cast<uint16_t>(sign | ((mantissa + 0x1000u) >> 13));
    }
    if (exponent >= 31) {
        return static_cast<uint16_t>(sign | 0x7C00u);
    }
    return static_cast<uint16_t>(sign | (static_cast<uint32_t>(exponent) << 10) | ((mantissa + 0x1000u) >> 13));
}

void fillPushGrading(PostPush &push, const ColorGrading &g) {
    if (!g.enabled) {
        return;
    }
    push.ints[1] |= GRADE_FLAG;
    push.grade[0] = g.temperature;
    push.grade[1] = g.tint;
    push.grade[2] = g.contrast;
    push.grade[3] = g.saturation;
    push.lift[0] = g.lift.x, push.lift[1] = g.lift.y, push.lift[2] = g.lift.z;
    push.gamma[0] = g.gamma.x, push.gamma[1] = g.gamma.y, push.gamma[2] = g.gamma.z;
    push.gain[0] = g.gain.x, push.gain[1] = g.gain.y, push.gain[2] = g.gain.z;
    if (g.lut && g.lutStrength > 0.0f) {
        push.ints[1] |= GRADE_LUT_FLAG;
        push.lift[3] = std::min(g.lutStrength, 1.0f);
    }
}

} // namespace

void Post::computeBarrier(VkCommandBuffer commands) {
    VkMemoryBarrier2 memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    memory.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    memory.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT;
    memory.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    memory.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.memoryBarrierCount = 1;
    dependency.pMemoryBarriers = &memory;
    vkCmdPipelineBarrier2(commands, &dependency);
}

void Post::writeImage(VkDescriptorSet set, uint32_t binding, VkDescriptorType type, VkImageView view, VkImageLayout layout) {
    VkDescriptorImageInfo info{VK_NULL_HANDLE, view, layout};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = set;
    write.dstBinding = binding;
    write.descriptorCount = 1;
    write.descriptorType = type;
    write.pImageInfo = &info;
    vkUpdateDescriptorSets(gpuInternal(*device_).device.device, 1, &write, 0, nullptr);
}

void Post::writeSampler(VkDescriptorSet set) {
    VkDescriptorImageInfo info{sampler_, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = set;
    write.dstBinding = 3;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
    write.pImageInfo = &info;
    vkUpdateDescriptorSets(gpuInternal(*device_).device.device, 1, &write, 0, nullptr);
}

bool Post::create(GpuDevice &device, Vfs &vfs, std::string *error) {
    STOK_PROFILE_ZONE("create post");
    device_ = &device;
    GpuDevice::Impl &gpu = gpuInternal(device);
    VkDevice vk = gpu.device.device;

    std::string readError;
    const std::optional<std::vector<uint8_t>> spirv = vfs.readFile("engine://shaders/post.spv", &readError);
    if (!spirv) {
        return failWith(error, std::format("cannot load shader engine://shaders/post.spv: {}", readError));
    }
    std::string message;
    module_ = gpu.createShaderModule(spirv->data(), spirv->size(), "post.spv", message);
    if (module_ == VK_NULL_HANDLE) {
        return failWith(error, message);
    }

    GpuSamplerDesc samplerDesc;
    samplerDesc.filter = VK_FILTER_LINEAR;
    samplerDesc.mipmap = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    samplerDesc.address = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerDesc.name = "sampler.post";
    sampler_ = gpu.createSampler(samplerDesc, message);
    if (sampler_ == VK_NULL_HANDLE) {
        return failWith(error, message);
    }

    const VkDescriptorType types[BINDING_COUNT] = {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                                   VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLER,
                                                   VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                                   VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE};
    VkDescriptorSetLayoutBinding bindings[BINDING_COUNT]{};
    VkDescriptorBindingFlags bindingFlags[BINDING_COUNT];
    for (uint32_t i = 0; i < BINDING_COUNT; ++i) {
        bindings[i].binding = i;
        bindings[i].descriptorType = types[i];
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = PUSH_STAGES;
        bindingFlags[i] = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT;
    }
    VkDescriptorSetLayoutBindingFlagsCreateInfo flags{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
    flags.bindingCount = BINDING_COUNT;
    flags.pBindingFlags = bindingFlags;
    VkDescriptorSetLayoutCreateInfo setInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    setInfo.pNext = &flags;
    setInfo.bindingCount = BINDING_COUNT;
    setInfo.pBindings = bindings;
    if (vkCreateDescriptorSetLayout(vk, &setInfo, nullptr, &setLayout_) != VK_SUCCESS) {
        return failWith(error, "cannot create the post descriptor set layout");
    }
    const VkPushConstantRange range{PUSH_STAGES, 0, sizeof(PostPush)};
    VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layoutInfo.setLayoutCount = 1;
    layoutInfo.pSetLayouts = &setLayout_;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &range;
    if (vkCreatePipelineLayout(vk, &layoutInfo, nullptr, &layout_) != VK_SUCCESS) {
        return failWith(error, "cannot create the post pipeline layout");
    }

    constexpr uint32_t SET_COUNT = 1 + 2 * MAX_BLOOM_LEVELS + 3 * MAX_INPUTS;
    const VkDescriptorPoolSize poolSizes[] = {{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 3 * SET_COUNT}, {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 3 * SET_COUNT},
                                              {VK_DESCRIPTOR_TYPE_SAMPLER, SET_COUNT}};
    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.maxSets = SET_COUNT;
    poolInfo.poolSizeCount = 3;
    poolInfo.pPoolSizes = poolSizes;
    if (vkCreateDescriptorPool(vk, &poolInfo, nullptr, &pool_) != VK_SUCCESS) {
        return failWith(error, "cannot create the post descriptor pool");
    }
    bool setsOk = true;
    const auto newSet = [&](const char *name, VkDescriptorSet *out) {
        VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        allocate.descriptorPool = pool_;
        allocate.descriptorSetCount = 1;
        allocate.pSetLayouts = &setLayout_;
        if (vkAllocateDescriptorSets(vk, &allocate, out) != VK_SUCCESS) {
            setsOk = false;
            return;
        }
        gpu.setObjectName(VK_OBJECT_TYPE_DESCRIPTOR_SET, reinterpret_cast<uint64_t>(*out), name);
    };
    newSet("post.exposureSet", &exposureSet_);
    for (uint32_t i = 0; i < MAX_INPUTS; ++i) {
        newSet("post.histogramSet", &histogramSets_[i]);
        newSet("post.tonemapSet", &tonemapSets_[i]);
        newSet("post.bloomInputSet", &inputDownSets_[i]);
    }
    for (uint32_t i = 0; i < MAX_BLOOM_LEVELS; ++i) {
        newSet("post.bloomDownSet", &downSets_[i]);
        newSet("post.bloomUpSet", &upSets_[i]);
    }
    if (!setsOk) {
        return failWith(error, "cannot allocate the post descriptor sets");
    }

    histogramPipeline_ = gpu.createComputePipeline(layout_, module_, "csHistogram", "pipeline.post_histogram", message);
    exposurePipeline_ = gpu.createComputePipeline(layout_, module_, "csExposure", "pipeline.post_exposure", message);
    downPipeline_ = gpu.createComputePipeline(layout_, module_, "csBloomDown", "pipeline.post_bloom_down", message);
    upPipeline_ = gpu.createComputePipeline(layout_, module_, "csBloomUp", "pipeline.post_bloom_up", message);
    if (histogramPipeline_ == VK_NULL_HANDLE || exposurePipeline_ == VK_NULL_HANDLE || downPipeline_ == VK_NULL_HANDLE || upPipeline_ == VK_NULL_HANDLE) {
        return failWith(error, message.empty() ? "cannot create the post compute pipelines" : message);
    }
    GpuGraphicsPipelineDesc desc;
    desc.name = "pipeline.tonemap";
    desc.layout = layout_;
    desc.vertex = module_;
    desc.fragment = module_;
    desc.vertexEntry = "vsPost";
    desc.fragmentEntry = "fsPost";
    desc.colorFormats = {VK_FORMAT_R8G8B8A8_SRGB};
    desc.cullMode = VK_CULL_MODE_NONE;
    tonemapPipeline_ = gpu.createGraphicsPipeline(desc, message);
    if (tonemapPipeline_ == VK_NULL_HANDLE) {
        return failWith(error, message);
    }
    GpuImageDesc lutDesc;
    lutDesc.width = LUT_STRIP_WIDTH;
    lutDesc.height = GRADING_LUT_SIZE;
    lutDesc.format = GpuFormat::Rgba16Float;
    lutDesc.usage = GpuImageUsage::Sampled | GpuImageUsage::TransferDst;
    lutDesc.tag = GpuMemoryTag::RenderTarget;
    lutDesc.name = "renderer.post_grading_lut";
    lut_ = device.createImage(lutDesc, error);
    if (lut_.isNull()) {
        return false;
    }
    GpuImageViewDesc lutView;
    lutView.name = "post.grading_lut.view";
    lutView_ = gpu.createImageView(lut_, lutView, message);
    if (lutView_ == VK_NULL_HANDLE) {
        return failWith(error, message);
    }
    bytes_ += gpuImageLevelBytes(GpuFormat::Rgba16Float, LUT_STRIP_WIDTH, GRADING_LUT_SIZE);
    return setLut(nullptr, error);
}

bool Post::setLut(const std::shared_ptr<const GradingLut> &lutIn, std::string *error) {
    STOK_PROFILE_ZONE("post set lut");
    const std::shared_ptr<const GradingLut> lut = lutIn ? lutIn : identityGradingLut();
    if (lut == lutData_) {
        return true;
    }
    if (lut->size != GRADING_LUT_SIZE || lut->rgb.size() != static_cast<size_t>(GRADING_LUT_SIZE) * GRADING_LUT_SIZE * GRADING_LUT_SIZE * 3) {
        return failWith(error, "the grading LUT is not 32^3");
    }
    device_->waitIdle(); // a frame in flight may still sample the old one
    constexpr uint32_t N = GRADING_LUT_SIZE;
    std::vector<uint16_t> halves(static_cast<size_t>(LUT_STRIP_WIDTH) * N * 4);
    for (uint32_t b = 0; b < N; ++b) {
        for (uint32_t g = 0; g < N; ++g) {
            for (uint32_t r = 0; r < N; ++r) {
                const size_t source = ((static_cast<size_t>(b) * N + g) * N + r) * 3;
                const size_t texel = (static_cast<size_t>(g) * LUT_STRIP_WIDTH + b * N + r) * 4;
                for (uint32_t c = 0; c < 3; ++c) {
                    halves[texel + c] = floatToHalf(lut->rgb[source + c]);
                }
                halves[texel + 3] = floatToHalf(1.0f);
            }
        }
    }
    if (!device_->uploadToImage(lut_, halves.data(), halves.size() * sizeof(uint16_t), false, error)) {
        return false;
    }
    lutData_ = lut;
    ++lutUploads_;
    return true;
}

void Post::destroySizeDependent() {
    if (device_ == nullptr) {
        return;
    }
    VkDevice vk = gpuInternal(*device_).device.device;
    for (VkImageView &view : bloomViews_) {
        if (view != VK_NULL_HANDLE) {
            vkDestroyImageView(vk, view, nullptr);
            view = VK_NULL_HANDLE;
        }
    }
    for (VkImageView *view : {&histogramView_, &exposureView_}) {
        if (*view != VK_NULL_HANDLE) {
            vkDestroyImageView(vk, *view, nullptr);
            *view = VK_NULL_HANDLE;
        }
    }
    for (GpuImageHandle *image : {&bloom_, &histogram_, &exposure_}) {
        if (!image->isNull()) {
            device_->destroyImage(*image);
            *image = {};
        }
    }
    bloomImage_ = histogramImage_ = exposureImage_ = VK_NULL_HANDLE;
    bytes_ = 0;
}

void Post::destroy() {
    if (device_ == nullptr) {
        return;
    }
    destroySizeDependent();
    GpuDevice::Impl &gpu = gpuInternal(*device_);
    VkDevice vk = gpu.device.device;
    if (lutView_ != VK_NULL_HANDLE) {
        vkDestroyImageView(vk, lutView_, nullptr);
        lutView_ = VK_NULL_HANDLE;
    }
    if (!lut_.isNull()) {
        device_->destroyImage(lut_);
        lut_ = {};
    }
    lutData_.reset();
    for (const VkPipeline pipeline : {histogramPipeline_, exposurePipeline_, downPipeline_, upPipeline_, tonemapPipeline_}) {
        if (pipeline != VK_NULL_HANDLE) {
            vkDestroyPipeline(vk, pipeline, nullptr);
        }
    }
    histogramPipeline_ = exposurePipeline_ = downPipeline_ = upPipeline_ = tonemapPipeline_ = VK_NULL_HANDLE;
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
    device_ = nullptr;
}

bool Post::resize(uint32_t width, uint32_t height, VkImageView hdrView, std::string *error) {
    STOK_PROFILE_ZONE("resize post");
    device_->waitIdle(); // the old images and the sets may still be in use by a frame in flight
    destroySizeDependent();
    GpuDevice::Impl &gpu = gpuInternal(*device_);
    width_ = width;
    height_ = height;
    bloomWidth_ = std::max(width / 2, 1u);
    bloomHeight_ = std::max(height / 2, 1u);
    levels_ = std::clamp(std::bit_width(std::min(bloomWidth_, bloomHeight_)), 1, static_cast<int>(MAX_BLOOM_LEVELS));
    histogramCleared_ = false;
    exposureWritten_ = false;

    const auto makeImage = [&](uint32_t w, uint32_t h, uint32_t mips, GpuFormat format, GpuImageUsage usage, const char *name, GpuImageHandle *handle,
                               VkImage *image) {
        GpuImageDesc desc;
        desc.width = w;
        desc.height = h;
        desc.mipLevels = mips;
        desc.format = format;
        desc.usage = usage;
        desc.tag = GpuMemoryTag::RenderTarget;
        desc.name = name;
        *handle = device_->createImage(desc, error);
        if (handle->isNull()) {
            return false;
        }
        std::lock_guard lock(gpu.resourceMutex);
        *image = gpu.images.get(*handle)->image;
        for (uint32_t mip = 0; mip < mips; ++mip) {
            bytes_ += gpuImageLevelBytes(format, std::max(w >> mip, 1u), std::max(h >> mip, 1u));
        }
        return true;
    };
    if (!makeImage(bloomWidth_, bloomHeight_, levels_, GpuFormat::Rgba16Float, GpuImageUsage::Storage | GpuImageUsage::Sampled | GpuImageUsage::TransferSrc,
                   "renderer.post_bloom", &bloom_, &bloomImage_) ||
        !makeImage(HISTOGRAM_BINS, 1, 1, GpuFormat::R32Uint, GpuImageUsage::Storage | GpuImageUsage::TransferDst, "renderer.post_histogram", &histogram_,
                   &histogramImage_) ||
        !makeImage(1, 1, 1, GpuFormat::R32Float, GpuImageUsage::Storage | GpuImageUsage::Sampled | GpuImageUsage::TransferSrc, "renderer.post_exposure",
                   &exposure_, &exposureImage_)) {
        destroySizeDependent();
        return false;
    }
    std::string message;
    const auto makeView = [&](GpuImageHandle image, uint32_t mip, const char *name, VkImageView *out) {
        GpuImageViewDesc desc;
        desc.baseMip = mip;
        desc.name = name;
        *out = gpu.createImageView(image, desc, message);
        return *out != VK_NULL_HANDLE;
    };
    bool viewsOk = makeView(histogram_, 0, "post.histogram.view", &histogramView_) && makeView(exposure_, 0, "post.exposure.view", &exposureView_);
    for (uint32_t i = 0; i < levels_ && viewsOk; ++i) {
        viewsOk = makeView(bloom_, i, "post.bloom.view", &bloomViews_[i]);
    }
    if (!viewsOk) {
        destroySizeDependent();
        return failWith(error, message);
    }

    constexpr VkImageLayout GENERAL = VK_IMAGE_LAYOUT_GENERAL;
    constexpr VkDescriptorType STORAGE = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    constexpr VkDescriptorType SAMPLED = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    writeImage(exposureSet_, 4, STORAGE, histogramView_, GENERAL);
    writeImage(exposureSet_, 5, STORAGE, exposureView_, GENERAL);
    for (uint32_t i = 1; i < levels_; ++i) {
        writeImage(downSets_[i], 1, SAMPLED, bloomViews_[i - 1], GENERAL);
        writeImage(downSets_[i], 2, STORAGE, bloomViews_[i], GENERAL);
        writeSampler(downSets_[i]);
    }
    for (uint32_t i = 0; i < levels_; ++i) {
        if (i + 1 < levels_) {
            writeImage(upSets_[i], 1, SAMPLED, bloomViews_[i + 1], GENERAL);
            writeImage(upSets_[i], 2, STORAGE, bloomViews_[i], GENERAL);
            writeSampler(upSets_[i]);
        }
    }
    for (uint32_t input = 0; input < MAX_INPUTS; ++input) {
        setInput(input, hdrView); // until the renderer points the others at the TAA histories
    }
    STOK_LOG_INFO(Render, "post chain: bloom {}x{} ({} levels), {:.2f} MiB", bloomWidth_, bloomHeight_, levels_, static_cast<double>(bytes_) / (1024.0 * 1024.0));
    return true;
}

void Post::setInput(uint32_t input, VkImageView view) {
    constexpr VkImageLayout GENERAL = VK_IMAGE_LAYOUT_GENERAL;
    constexpr VkImageLayout READ_ONLY = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    constexpr VkDescriptorType STORAGE = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    constexpr VkDescriptorType SAMPLED = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    writeImage(histogramSets_[input], 0, SAMPLED, view, READ_ONLY);
    writeImage(histogramSets_[input], 4, STORAGE, histogramView_, GENERAL);
    writeImage(inputDownSets_[input], 1, SAMPLED, view, READ_ONLY);
    writeImage(inputDownSets_[input], 2, STORAGE, bloomViews_[0], GENERAL);
    writeSampler(inputDownSets_[input]);
    writeImage(tonemapSets_[input], 0, SAMPLED, view, READ_ONLY);
    writeImage(tonemapSets_[input], 1, SAMPLED, bloomViews_[0], READ_ONLY);
    writeSampler(tonemapSets_[input]);
    writeImage(tonemapSets_[input], 6, SAMPLED, exposureView_, READ_ONLY);
    writeImage(tonemapSets_[input], 7, SAMPLED, lutView_, READ_ONLY);
}

void Post::recordCompute(VkCommandBuffer commands, const Params &params, uint32_t input) {
    STOK_PROFILE_ZONE("post compute");
    PostPush push{};
    push.params[0] = params.exposure;
    push.params[1] = params.bloomStrength;
    push.params[2] = params.deltaSeconds;
    push.params[3] = params.adaptationSpeed;
    push.ints[0] = params.tonemap;
    push.ints[1] = (params.bloom ? 1u : 0u) | (params.autoExposure ? 2u : 0u);
    push.ints[2] = width_;
    push.ints[3] = height_;
    const auto dispatch = [&](VkPipeline pipeline, VkDescriptorSet set, uint32_t destinationWidth, uint32_t destinationHeight, uint32_t groupsX,
                              uint32_t groupsY) {
        push.more[0] = destinationWidth;
        push.more[1] = destinationHeight;
        push.more[2] = exposureWritten_ ? 0u : 1u;
        vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &set, 0, nullptr);
        vkCmdPushConstants(commands, layout_, PUSH_STAGES, 0, sizeof(push), &push);
        vkCmdDispatch(commands, groupsX, groupsY, 1);
    };
    if (params.autoExposure) {
        STOK_PROFILE_ZONE("exposure");
        if (!histogramCleared_) {
            const VkClearColorValue zero{};
            const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdClearColorImage(commands, histogramImage_, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &range);
            computeBarrier(commands);
            histogramCleared_ = true;
        }
        dispatch(histogramPipeline_, histogramSets_[input], width_, height_, ceilDiv(width_, 16), ceilDiv(height_, 16));
        computeBarrier(commands);
        dispatch(exposurePipeline_, exposureSet_, 1, 1, 1, 1);
        exposureWritten_ = true;
        computeBarrier(commands);
    }
    if (params.bloom) {
        STOK_PROFILE_ZONE("bloom");
        for (uint32_t i = 0; i < levels_; ++i) {
            const uint32_t w = std::max(bloomWidth_ >> i, 1u);
            const uint32_t h = std::max(bloomHeight_ >> i, 1u);
            dispatch(downPipeline_, i == 0 ? inputDownSets_[input] : downSets_[i], w, h, ceilDiv(w, 8), ceilDiv(h, 8));
            computeBarrier(commands);
        }
        for (uint32_t i = levels_ - 1; i-- > 0;) {
            const uint32_t w = std::max(bloomWidth_ >> i, 1u);
            const uint32_t h = std::max(bloomHeight_ >> i, 1u);
            dispatch(upPipeline_, upSets_[i], w, h, ceilDiv(w, 8), ceilDiv(h, 8));
            computeBarrier(commands);
        }
    }
}

void Post::recordTonemap(VkCommandBuffer commands, VkImageView targetView, const Params &params, uint32_t input) {
    STOK_PROFILE_ZONE("tonemap");
    VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    color.imageView = targetView;
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; // the triangle covers every pixel
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    const VkRect2D area{{0, 0}, {width_, height_}};
    VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
    rendering.renderArea = area;
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachments = &color;
    vkCmdBeginRendering(commands, &rendering);
    const VkViewport viewport{0.0f, 0.0f, static_cast<float>(width_), static_cast<float>(height_), 0.0f, 1.0f};
    vkCmdSetViewport(commands, 0, 1, &viewport);
    vkCmdSetScissor(commands, 0, 1, &area);
    PostPush push{};
    push.params[0] = params.exposure;
    push.params[1] = params.bloomStrength;
    push.ints[0] = params.tonemap;
    push.ints[1] = (params.bloom ? 1u : 0u) | (params.autoExposure ? 2u : 0u);
    push.ints[2] = width_;
    push.ints[3] = height_;
    fillPushGrading(push, params.grading);
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, tonemapPipeline_);
    vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &tonemapSets_[input], 0, nullptr);
    vkCmdPushConstants(commands, layout_, PUSH_STAGES, 0, sizeof(push), &push);
    vkCmdDraw(commands, 3, 1, 0, 0);
    vkCmdEndRendering(commands);
}

bool Post::readImage(PostImage which, uint32_t mip, std::vector<float> *rgba, uint32_t *width, uint32_t *height, std::string *error) {
    VkImage image = which == PostImage::Bloom ? bloomImage_ : exposureImage_;
    if (image == VK_NULL_HANDLE) {
        return failWith(error, "the post chain has no images yet");
    }
    if (which == PostImage::Exposure && !exposureWritten_) {
        return failWith(error, "the exposure was never computed (render a lit frame with RenderView::post.autoExposure first)");
    }
    const uint32_t mips = which == PostImage::Bloom ? levels_ : 1;
    if (mip >= mips) {
        return failWith(error, std::format("the image has {} mip level(s), not {}", mips, mip + 1));
    }
    const uint32_t w = which == PostImage::Bloom ? std::max(bloomWidth_ >> mip, 1u) : 1u;
    const uint32_t h = which == PostImage::Bloom ? std::max(bloomHeight_ >> mip, 1u) : 1u;
    const uint32_t texelBytes = which == PostImage::Bloom ? 8 : 4;
    GpuBufferDesc bufferDesc;
    bufferDesc.size = static_cast<uint64_t>(w) * h * texelBytes;
    bufferDesc.usage = GpuBufferUsage::TransferDst;
    bufferDesc.location = GpuMemoryLocation::Readback;
    bufferDesc.tag = GpuMemoryTag::Readback;
    bufferDesc.name = "post.readback";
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
            barrier.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.image = image;
            barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, mip, 1, 0, 1};
            VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            dependency.imageMemoryBarrierCount = 1;
            dependency.pImageMemoryBarriers = &barrier;
            vkCmdPipelineBarrier2(commands, &dependency);
            VkBufferImageCopy region{};
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip, 0, 1};
            region.imageExtent = {w, h, 1};
            vkCmdCopyImageToBuffer(commands, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, vkBuffer, 1, &region);
            barrier.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
            barrier.srcAccessMask = 0;
            barrier.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            barrier.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT;
            barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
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
        if (which == PostImage::Bloom) {
            const uint16_t *halves = static_cast<const uint16_t *>(data->mapped);
            rgba->resize(static_cast<size_t>(w) * h * 4);
            for (size_t i = 0; i < rgba->size(); ++i) {
                (*rgba)[i] = halfToFloat(halves[i]);
            }
        } else {
            rgba->resize(1);
            std::memcpy(rgba->data(), data->mapped, sizeof(float));
        }
    }
    device_->destroyBuffer(buffer);
    *width = w;
    *height = h;
    return true;
}

} // namespace stok
