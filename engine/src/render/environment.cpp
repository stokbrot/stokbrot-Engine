#include "render/environment.hpp"

#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/vfs.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <limits>

STOK_DECLARE_LOG_CATEGORY(Render)

namespace stok {

namespace {

// What shaders/ibl.slang reads from the push constants (64 bytes)
struct IblPush {
    float params[4]; // x: roughness
    float sun[4];
    float color[4];
    uint32_t ints[4]; // x: size of the target, y: source lod, z: sample count, w: environment source (0 sky, 1 colour, 2 HDRI)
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

} // namespace

bool Environment::Key::operator==(const Key &other) const {
    if (mode != other.mode || hdri != other.hdri) {
        return false;
    }
    for (int i = 0; i < 3; ++i) { // rounding of the normalised sun must not look like a change
        if (std::abs(sun[i] - other.sun[i]) > 1e-5f || std::abs(color[i] - other.color[i]) > 1e-6f) {
            return false;
        }
    }
    return true;
}

EnvironmentMode Environment::effectiveMode(const EnvironmentSettings &settings) {
    if (settings.mode == EnvironmentMode::Hdri && settings.hdri == nullptr) {
        return EnvironmentMode::Off;
    }
    return settings.mode;
}

Environment::Key Environment::keyOf(const EnvironmentSettings &settings) {
    Key key;
    key.mode = effectiveMode(settings);
    if (key.mode == EnvironmentMode::Sky) {
        const float length = std::sqrt(settings.sunDirection[0] * settings.sunDirection[0] + settings.sunDirection[1] * settings.sunDirection[1] +
                                       settings.sunDirection[2] * settings.sunDirection[2]);
        if (length > 1e-6f) {
            for (int i = 0; i < 3; ++i) {
                key.sun[i] = settings.sunDirection[i] / length;
            }
        } else {
            key.sun[1] = 1.0f;
        }
    } else if (key.mode == EnvironmentMode::Color) {
        std::copy(settings.color, settings.color + 3, key.color);
    } else if (key.mode == EnvironmentMode::Hdri) {
        key.hdri = settings.hdri.get();
    }
    return key;
}

bool Environment::needsCompute(const EnvironmentSettings &settings) const {
    return !baked_ || !(key_ == keyOf(settings));
}

VkImageView Environment::view(GpuImageHandle image, GpuViewKind kind, uint32_t baseMip, uint32_t mips, uint32_t layers, const std::string &name,
                              std::string *error) {
    GpuImageViewDesc desc;
    desc.kind = kind;
    desc.baseMip = baseMip;
    desc.mipCount = mips;
    desc.layerCount = layers;
    desc.name = name;
    std::string message;
    const VkImageView result = gpuInternal(*device_).createImageView(image, desc, message);
    if (result == VK_NULL_HANDLE) {
        failWith(error, message);
        return VK_NULL_HANDLE;
    }
    views_.push_back(result);
    return result;
}

bool Environment::makeViews(std::string *error) {
    for (uint32_t level = 0; level < ENV_MIPS; ++level) {
        environmentStorage_[level] = view(environment_, GpuViewKind::Image2DArray, level, 1, 6, std::format("ibl.environment.storage{}", level), error);
        if (environmentStorage_[level] == VK_NULL_HANDLE) {
            return false;
        }
        environmentLevelCube_[level] = view(environment_, GpuViewKind::Cube, level, 1, 6, std::format("ibl.environment.level{}", level), error);
        if (environmentLevelCube_[level] == VK_NULL_HANDLE) {
            return false;
        }
    }
    environmentCube_ = view(environment_, GpuViewKind::Cube, 0, ENV_MIPS, 6, "ibl.environment.cube", error);
    irradianceStorage_ = view(irradiance_, GpuViewKind::Image2DArray, 0, 1, 6, "ibl.irradiance.storage", error);
    irradianceCube_ = view(irradiance_, GpuViewKind::Cube, 0, 1, 6, "ibl.irradiance.cube", error);
    specularCube_ = view(specular_, GpuViewKind::Cube, 0, SPECULAR_MIPS, 6, "ibl.specular.cube", error);
    brdfStorage_ = view(brdf_, GpuViewKind::Image2DArray, 0, 1, 1, "ibl.brdf.storage", error);
    brdfView_ = view(brdf_, GpuViewKind::Image2D, 0, 1, 1, "ibl.brdf.view", error);
    for (uint32_t mip = 0; mip < SPECULAR_MIPS; ++mip) {
        specularStorage_[mip] = view(specular_, GpuViewKind::Image2DArray, mip, 1, 6, std::format("ibl.specular.storage{}", mip), error);
    }
    for (const VkImageView v : views_) {
        if (v == VK_NULL_HANDLE) {
            return false;
        }
    }
    return environmentCube_ != VK_NULL_HANDLE && irradianceStorage_ != VK_NULL_HANDLE && irradianceCube_ != VK_NULL_HANDLE &&
           specularCube_ != VK_NULL_HANDLE && brdfStorage_ != VK_NULL_HANDLE && brdfView_ != VK_NULL_HANDLE;
}

void Environment::writeSet(VkDescriptorSet set, VkImageView storage, VkImageView sampledCube, VkImageView sampled2d) {
    VkDevice vk = gpuInternal(*device_).device.device;
    VkDescriptorImageInfo infos[4]{};
    VkWriteDescriptorSet writes[4]{};
    uint32_t count = 0;
    const auto add = [&](uint32_t binding, VkDescriptorType type, VkImageView imageView, VkSampler sampler, VkImageLayout layout) {
        infos[count] = {sampler, imageView, layout};
        writes[count] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        writes[count].dstSet = set;
        writes[count].dstBinding = binding;
        writes[count].descriptorCount = 1;
        writes[count].descriptorType = type;
        writes[count].pImageInfo = &infos[count];
        ++count;
    };
    if (storage != VK_NULL_HANDLE) {
        add(0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, storage, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL);
    }
    if (sampledCube != VK_NULL_HANDLE) {
        add(1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, sampledCube, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL);
    }
    add(2, VK_DESCRIPTOR_TYPE_SAMPLER, VK_NULL_HANDLE, sampler_, VK_IMAGE_LAYOUT_UNDEFINED);
    if (sampled2d != VK_NULL_HANDLE) {
        add(3, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, sampled2d, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
    vkUpdateDescriptorSets(vk, count, writes, 0, nullptr);
}

bool Environment::create(GpuDevice &device, Vfs &vfs, std::string *error) {
    STOK_PROFILE_ZONE("create environment");
    device_ = &device;
    GpuDevice::Impl &gpu = gpuInternal(device);
    VkDevice vk = gpu.device.device;

    std::string readError;
    const std::optional<std::vector<uint8_t>> spirv = vfs.readFile("engine://shaders/ibl.spv", &readError);
    if (!spirv) {
        return failWith(error, std::format("cannot load shader engine://shaders/ibl.spv: {}", readError));
    }
    std::string message;
    module_ = gpu.createShaderModule(spirv->data(), spirv->size(), "ibl.spv", message);
    if (module_ == VK_NULL_HANDLE) {
        return failWith(error, message);
    }

    const auto makeImage = [&](uint32_t size, uint32_t mips, uint32_t layers, bool cube, const char *name, GpuImageHandle *handle, VkImage *image) {
        GpuImageDesc desc;
        desc.width = desc.height = size;
        desc.mipLevels = mips;
        desc.layers = layers;
        desc.cube = cube;
        desc.format = GpuFormat::Rgba16Float;
        desc.usage = GpuImageUsage::Storage | GpuImageUsage::Sampled | GpuImageUsage::TransferSrc;
        desc.tag = GpuMemoryTag::RenderTarget;
        desc.name = name;
        *handle = device.createImage(desc, error);
        if (handle->isNull()) {
            return false;
        }
        std::lock_guard lock(gpu.resourceMutex);
        *image = gpu.images.get(*handle)->image;
        uint64_t texels = 0;
        for (uint32_t mip = 0; mip < mips; ++mip) {
            texels += static_cast<uint64_t>(std::max(size >> mip, 1u)) * std::max(size >> mip, 1u);
        }
        bytes_ += texels * layers * 8;
        return true;
    };
    if (!makeImage(ENV_SIZE, ENV_MIPS, 6, true, "renderer.ibl_environment", &environment_, &environmentImage_) ||
        !makeImage(IRRADIANCE_SIZE, 1, 6, true, "renderer.ibl_irradiance", &irradiance_, &irradianceImage_) ||
        !makeImage(SPECULAR_SIZE, SPECULAR_MIPS, 6, true, "renderer.ibl_specular", &specular_, &specularImage_) ||
        !makeImage(BRDF_SIZE, 1, 1, false, "renderer.ibl_brdf", &brdf_, &brdfImage_)) {
        return false;
    }
    if (!makeViews(error)) {
        return false;
    }

    GpuSamplerDesc samplerDesc;
    samplerDesc.filter = VK_FILTER_LINEAR;
    samplerDesc.mipmap = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    samplerDesc.address = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerDesc.name = "sampler.ibl";
    sampler_ = gpu.createSampler(samplerDesc, message);
    if (sampler_ == VK_NULL_HANDLE) {
        return failWith(error, message);
    }

    // the compute set: 0 storage image (the target), 1 source cube, 2 sampler, 3 equirectangular source; the sources are only bound where used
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
        return failWith(error, "cannot create the IBL descriptor set layout");
    }
    const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(IblPush)};
    VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layoutInfo.setLayoutCount = 1;
    layoutInfo.pSetLayouts = &setLayout_;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &range;
    if (vkCreatePipelineLayout(vk, &layoutInfo, nullptr, &layout_) != VK_SUCCESS) {
        return failWith(error, "cannot create the IBL pipeline layout");
    }
    constexpr uint32_t SET_COUNT = 1 + (ENV_MIPS - 1) + 1 + SPECULAR_MIPS + 1;
    const VkDescriptorPoolSize poolSizes[] = {{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, SET_COUNT}, {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 2 * SET_COUNT},
                                              {VK_DESCRIPTOR_TYPE_SAMPLER, SET_COUNT}};
    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.maxSets = SET_COUNT;
    poolInfo.poolSizeCount = 3;
    poolInfo.pPoolSizes = poolSizes;
    if (vkCreateDescriptorPool(vk, &poolInfo, nullptr, &pool_) != VK_SUCCESS) {
        return failWith(error, "cannot create the IBL descriptor pool");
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
    bool setsOk = newSet("ibl.environmentSet", &environmentSet_) && newSet("ibl.irradianceSet", &irradianceSet_) && newSet("ibl.brdfSet", &brdfSet_);
    for (uint32_t i = 0; i < ENV_MIPS - 1 && setsOk; ++i) {
        setsOk = newSet("ibl.downsampleSet", &downsampleSets_[i]);
    }
    for (uint32_t i = 0; i < SPECULAR_MIPS && setsOk; ++i) {
        setsOk = newSet("ibl.specularSet", &specularSets_[i]);
    }
    if (!setsOk) {
        return failWith(error, "cannot allocate the IBL descriptor sets");
    }
    writeSet(environmentSet_, environmentStorage_[0], VK_NULL_HANDLE, VK_NULL_HANDLE);
    for (uint32_t i = 0; i < ENV_MIPS - 1; ++i) {
        writeSet(downsampleSets_[i], environmentStorage_[i + 1], environmentLevelCube_[i], VK_NULL_HANDLE);
    }
    writeSet(irradianceSet_, irradianceStorage_, environmentCube_, VK_NULL_HANDLE);
    for (uint32_t i = 0; i < SPECULAR_MIPS; ++i) {
        writeSet(specularSets_[i], specularStorage_[i], environmentCube_, VK_NULL_HANDLE);
    }
    writeSet(brdfSet_, brdfStorage_, VK_NULL_HANDLE, VK_NULL_HANDLE);

    environmentPipeline_ = gpu.createComputePipeline(layout_, module_, "csEnvironment", "pipeline.ibl_environment", message);
    downsamplePipeline_ = gpu.createComputePipeline(layout_, module_, "csDownsample", "pipeline.ibl_downsample", message);
    irradiancePipeline_ = gpu.createComputePipeline(layout_, module_, "csIrradiance", "pipeline.ibl_irradiance", message);
    specularPipeline_ = gpu.createComputePipeline(layout_, module_, "csSpecular", "pipeline.ibl_specular", message);
    brdfPipeline_ = gpu.createComputePipeline(layout_, module_, "csBrdf", "pipeline.ibl_brdf", message);
    if (environmentPipeline_ == VK_NULL_HANDLE || downsamplePipeline_ == VK_NULL_HANDLE || irradiancePipeline_ == VK_NULL_HANDLE ||
        specularPipeline_ == VK_NULL_HANDLE || brdfPipeline_ == VK_NULL_HANDLE) {
        return failWith(error, message.empty() ? "cannot create the IBL compute pipelines" : message);
    }
    STOK_LOG_INFO(Render, "environment maps: cube {} ({} mips), irradiance {}, specular {} ({} mips), BRDF LUT {} ({:.1f} MiB)", ENV_SIZE, ENV_MIPS,
                  IRRADIANCE_SIZE, SPECULAR_SIZE, SPECULAR_MIPS, BRDF_SIZE, static_cast<double>(bytes_) / (1024.0 * 1024.0));
    return true;
}

void Environment::destroy() {
    if (device_ == nullptr) {
        return;
    }
    GpuDevice::Impl &gpu = gpuInternal(*device_);
    VkDevice vk = gpu.device.device;
    for (const VkPipeline pipeline : {environmentPipeline_, downsamplePipeline_, irradiancePipeline_, specularPipeline_, brdfPipeline_}) {
        if (pipeline != VK_NULL_HANDLE) {
            vkDestroyPipeline(vk, pipeline, nullptr);
        }
    }
    environmentPipeline_ = downsamplePipeline_ = irradiancePipeline_ = specularPipeline_ = brdfPipeline_ = VK_NULL_HANDLE;
    if (pool_ != VK_NULL_HANDLE) { // frees the sets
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
    if (equirectView_ != VK_NULL_HANDLE) {
        vkDestroyImageView(vk, equirectView_, nullptr);
        equirectView_ = VK_NULL_HANDLE;
    }
    for (const VkImageView v : views_) {
        if (v != VK_NULL_HANDLE) {
            vkDestroyImageView(vk, v, nullptr);
        }
    }
    views_.clear();
    for (GpuImageHandle *image : {&environment_, &irradiance_, &specular_, &brdf_, &equirect_}) {
        if (!image->isNull()) {
            device_->destroyImage(*image);
            *image = {};
        }
    }
    device_ = nullptr;
}

bool Environment::prepare(const EnvironmentSettings &settings, std::string *error) {
    if (effectiveMode(settings) != EnvironmentMode::Hdri || !needsCompute(settings)) {
        return true;
    }
    STOK_PROFILE_ZONE("upload HDRI");
    const HdrImage &hdri = *settings.hdri;
    if (hdri.width == 0 || hdri.height == 0 || hdri.rgb.size() != static_cast<size_t>(hdri.width) * hdri.height * 3) {
        return failWith(error, "RenderView::environment.hdri is empty or its pixel array does not match its size");
    }
    GpuDevice::Impl &gpu = gpuInternal(*device_);
    device_->waitIdle(); // a frame in flight may still read the old image through the environment set
    if (equirectView_ != VK_NULL_HANDLE) {
        vkDestroyImageView(gpu.device.device, equirectView_, nullptr);
        equirectView_ = VK_NULL_HANDLE;
    }
    if (!equirect_.isNull()) {
        device_->destroyImage(equirect_);
        equirect_ = {};
    }
    GpuImageDesc desc;
    desc.width = hdri.width;
    desc.height = hdri.height;
    desc.format = GpuFormat::Rgba16Float;
    desc.usage = GpuImageUsage::Sampled | GpuImageUsage::TransferDst;
    desc.tag = GpuMemoryTag::Texture;
    desc.name = "renderer.ibl_equirect";
    equirect_ = device_->createImage(desc, error);
    if (equirect_.isNull()) {
        return false;
    }
    std::vector<uint16_t> halves(static_cast<size_t>(hdri.width) * hdri.height * 4);
    for (size_t i = 0; i < static_cast<size_t>(hdri.width) * hdri.height; ++i) {
        for (size_t c = 0; c < 3; ++c) {
            halves[i * 4 + c] = floatToHalf(hdri.rgb[i * 3 + c]);
        }
        halves[i * 4 + 3] = floatToHalf(1.0f);
    }
    if (!device_->uploadToImage(equirect_, halves.data(), halves.size() * sizeof(uint16_t), false, error)) {
        return false;
    }
    std::string message;
    GpuImageViewDesc viewDesc;
    viewDesc.name = "ibl.equirect.view";
    equirectView_ = gpu.createImageView(equirect_, viewDesc, message);
    if (equirectView_ == VK_NULL_HANDLE) {
        return failWith(error, message);
    }
    writeSet(environmentSet_, environmentStorage_[0], VK_NULL_HANDLE, equirectView_);
    return true;
}

void Environment::computeBarrier(VkCommandBuffer commands) {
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

void Environment::record(VkCommandBuffer commands, const EnvironmentSettings &settings) {
    STOK_PROFILE_ZONE("record IBL bake");
    const Key key = keyOf(settings);
    const bool bakeMaps = !baked_ || !(key_ == key);
    const auto dispatch = [&](VkPipeline pipeline, VkDescriptorSet set, const IblPush &push, uint32_t size, uint32_t faces) {
        vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &set, 0, nullptr);
        vkCmdPushConstants(commands, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
        vkCmdDispatch(commands, (size + 7) / 8, (size + 7) / 8, faces);
        computeBarrier(commands);
    };
    if (bakeMaps) {
        IblPush push{};
        std::copy(key.sun, key.sun + 3, push.sun);
        std::copy(key.color, key.color + 3, push.color);
        push.ints[0] = ENV_SIZE;
        push.ints[3] = key.mode == EnvironmentMode::Sky ? 0u : key.mode == EnvironmentMode::Hdri ? 2u : 1u; // Off bakes the black colour
        dispatch(environmentPipeline_, environmentSet_, push, ENV_SIZE, 6);
        for (uint32_t level = 0; level + 1 < ENV_MIPS; ++level) {
            IblPush down{};
            down.ints[0] = ENV_SIZE >> (level + 1);
            down.ints[1] = level;
            dispatch(downsamplePipeline_, downsampleSets_[level], down, down.ints[0], 6);
        }
        IblPush irradiance{};
        irradiance.ints[0] = IRRADIANCE_SIZE;
        irradiance.ints[1] = IRRADIANCE_SOURCE_LOD;
        dispatch(irradiancePipeline_, irradianceSet_, irradiance, IRRADIANCE_SIZE, 6);
        for (uint32_t mip = 0; mip < SPECULAR_MIPS; ++mip) {
            IblPush specular{};
            specular.params[0] = static_cast<float>(mip) / static_cast<float>(SPECULAR_MIPS - 1);
            specular.ints[0] = std::max(SPECULAR_SIZE >> mip, 1u);
            specular.ints[2] = SPECULAR_SAMPLES;
            dispatch(specularPipeline_, specularSets_[mip], specular, specular.ints[0], 6);
        }
        key_ = key;
        baked_ = true;
        ++recomputes_;
    }
    if (!brdfBaked_) {
        IblPush brdfPush{};
        brdfPush.ints[0] = BRDF_SIZE;
        brdfPush.ints[2] = BRDF_SAMPLES;
        dispatch(brdfPipeline_, brdfSet_, brdfPush, BRDF_SIZE, 1);
        brdfBaked_ = true;
    }
}

bool Environment::readMap(EnvironmentMap map, uint32_t mip, std::vector<float> *rgba, uint32_t *size, std::string *error) {
    if (!baked_) {
        return failWith(error, "the environment maps were never computed (render a lit frame with an environment first)");
    }
    VkImage image = VK_NULL_HANDLE;
    uint32_t baseSize = 0;
    uint32_t mips = 1;
    uint32_t layers = 6;
    switch (map) {
    case EnvironmentMap::Environment: image = environmentImage_; baseSize = ENV_SIZE; mips = ENV_MIPS; break;
    case EnvironmentMap::Irradiance: image = irradianceImage_; baseSize = IRRADIANCE_SIZE; break;
    case EnvironmentMap::Specular: image = specularImage_; baseSize = SPECULAR_SIZE; mips = SPECULAR_MIPS; break;
    case EnvironmentMap::BrdfLut: image = brdfImage_; baseSize = BRDF_SIZE; layers = 1; break;
    }
    if (mip >= mips) {
        return failWith(error, std::format("the map has {} mip levels, not {}", mips, mip + 1));
    }
    const uint32_t side = std::max(baseSize >> mip, 1u);
    const uint64_t texels = static_cast<uint64_t>(side) * side * layers;
    GpuBufferDesc bufferDesc;
    bufferDesc.size = texels * 8;
    bufferDesc.usage = GpuBufferUsage::TransferDst;
    bufferDesc.location = GpuMemoryLocation::Readback;
    bufferDesc.tag = GpuMemoryTag::Readback;
    bufferDesc.name = "ibl.readback";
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
            barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, mip, 1, 0, layers};
            VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            dependency.imageMemoryBarrierCount = 1;
            dependency.pImageMemoryBarriers = &barrier;
            vkCmdPipelineBarrier2(commands, &dependency);
            VkBufferImageCopy region{};
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip, 0, layers};
            region.imageExtent = {side, side, 1};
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

} // namespace stok
