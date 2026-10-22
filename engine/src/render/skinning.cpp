#include "render/skinning.hpp"

#include "stok/core/assert.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/vfs.hpp"

#include <algorithm>
#include <cstring>
#include <format>

STOK_DECLARE_LOG_CATEGORY(Render)

namespace stok {

namespace {

// What shaders/skin.slang reads from the push constants (40 bytes)
struct SkinPush {
    uint64_t source;
    uint64_t skin;
    uint64_t palette;
    uint64_t target;
    uint32_t vertexCount;
    uint32_t pad;
};
static_assert(sizeof(SkinPush) == 40);

constexpr uint32_t GROUP_SIZE = 64; // numthreads of csSkin

bool failWith(std::string *error, const std::string &message) {
    if (error != nullptr) {
        *error = message;
    }
    return false;
}

} // namespace

bool Skinning::create(GpuDevice &device, Vfs &vfs, std::string *error) {
    STOK_PROFILE_ZONE("create skinning");
    device_ = &device;
    GpuDevice::Impl &gpu = gpuInternal(device);
    std::string readError;
    const std::optional<std::vector<uint8_t>> spirv = vfs.readFile("engine://shaders/skin.spv", &readError);
    if (!spirv) {
        device_ = nullptr;
        return failWith(error, std::format("cannot load shader engine://shaders/skin.spv: {}", readError));
    }
    std::string message;
    module_ = gpu.createShaderModule(spirv->data(), spirv->size(), "skin.spv", message);
    if (module_ == VK_NULL_HANDLE) {
        device_ = nullptr;
        return failWith(error, message);
    }
    const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(SkinPush)};
    VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &range;
    if (vkCreatePipelineLayout(gpu.device.device, &layoutInfo, nullptr, &layout_) != VK_SUCCESS) {
        destroy();
        return failWith(error, "cannot create the skinning pipeline layout");
    }
    pipeline_ = gpu.createComputePipeline(layout_, module_, "main", "pipeline.skin", message);
    if (pipeline_ == VK_NULL_HANDLE) {
        destroy();
        return failWith(error, message);
    }
    return true;
}

void Skinning::destroy() {
    if (device_ == nullptr && module_ == VK_NULL_HANDLE) {
        return;
    }
    if (device_ != nullptr) {
        GpuDevice::Impl &gpu = gpuInternal(*device_);
        for (SlotBuffers &slot : slots_) {
            device_->destroyBuffer(slot.palette);
            device_->destroyBuffer(slot.skinned);
            slot = {};
        }
        if (pipeline_ != VK_NULL_HANDLE) {
            vkDestroyPipeline(gpu.device.device, pipeline_, nullptr);
        }
        if (layout_ != VK_NULL_HANDLE) {
            vkDestroyPipelineLayout(gpu.device.device, layout_, nullptr);
        }
        if (module_ != VK_NULL_HANDLE) {
            vkDestroyShaderModule(gpu.device.device, module_, nullptr);
        }
    }
    pipeline_ = VK_NULL_HANDLE;
    layout_ = VK_NULL_HANDLE;
    module_ = VK_NULL_HANDLE;
    device_ = nullptr;
    jobs_.clear();
}

void Skinning::begin(uint32_t slot) {
    slot_ = slot;
    jobs_.clear();
    palettes_.clear();
    totalVertices_ = 0;
    vertices_ = 0;
    joints_ = 0;
}

uint32_t Skinning::add(const void *meshKey, uint64_t sourceAddress, uint64_t skinAddress, uint32_t vertexCount, const float *palette, uint32_t jointCount) {
    for (const Job &job : jobs_) {
        if (job.meshKey == meshKey && job.paletteKey == palette) {
            return job.firstVertex;
        }
    }
    Job job{};
    job.meshKey = meshKey;
    job.paletteKey = palette;
    job.sourceAddress = sourceAddress;
    job.skinAddress = skinAddress;
    job.vertexCount = vertexCount;
    job.firstVertex = totalVertices_;
    job.paletteFloat = static_cast<uint32_t>(palettes_.size());
    palettes_.insert(palettes_.end(), palette, palette + static_cast<size_t>(jointCount) * 16);
    totalVertices_ += vertexCount;
    vertices_ += vertexCount;
    joints_ += jointCount;
    jobs_.push_back(job);
    return job.firstVertex;
}

uint64_t Skinning::finish(uint32_t slot) {
    STOK_PROFILE_ZONE("skinning upload");
    if (jobs_.empty()) {
        return 0;
    }
    GpuDevice::Impl &gpu = gpuInternal(*device_);
    SlotBuffers &buffers = slots_[slot];
    const uint64_t paletteBytes = palettes_.size() * sizeof(float);
    const uint64_t skinnedBytes = static_cast<uint64_t>(totalVertices_) * VERTEX_BYTES;
    const auto grow = [&](GpuBufferHandle &buffer, uint64_t &capacity, uint64_t needed, GpuMemoryLocation location, const char *what, uint64_t *address) {
        if (needed <= capacity) {
            return;
        }
        if (!buffer.isNull()) {
            device_->retireBuffer(buffer); // the frame that used it may still be in flight
        }
        GpuBufferDesc desc;
        desc.size = std::max<uint64_t>(needed * 2, 4096);
        desc.usage = GpuBufferUsage::Storage | GpuBufferUsage::DeviceAddress;
        desc.location = location;
        desc.tag = GpuMemoryTag::Misc;
        desc.name = std::format("render.skin.{}.{}", what, slot);
        std::string error;
        buffer = device_->createBuffer(desc, &error);
        STOK_VERIFY(!buffer.isNull(), "cannot create the skinning {} buffer: {}", what, error);
        capacity = desc.size;
        *address = device_->bufferAddress(buffer);
    };
    grow(buffers.palette, buffers.paletteCapacity, paletteBytes, GpuMemoryLocation::Upload, "palettes", &buffers.paletteAddress);
    grow(buffers.skinned, buffers.skinnedCapacity, skinnedBytes, GpuMemoryLocation::Device, "vertices", &buffers.skinnedAddress);
    std::memcpy(device_->mappedData(buffers.palette), palettes_.data(), paletteBytes);
    {
        std::lock_guard lock(gpu.resourceMutex);
        vmaFlushAllocation(gpu.allocator, gpu.buffers.get(buffers.palette)->allocation, 0, paletteBytes);
    }
    return buffers.skinnedAddress;
}

void Skinning::record(VkCommandBuffer commands) {
    STOK_PROFILE_ZONE("skinning dispatch");
    if (jobs_.empty()) {
        return;
    }
    const SlotBuffers &buffers = slots_[slot_];
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_);
    for (const Job &job : jobs_) {
        SkinPush push{};
        push.source = job.sourceAddress;
        push.skin = job.skinAddress;
        push.palette = buffers.paletteAddress + static_cast<uint64_t>(job.paletteFloat) * sizeof(float);
        push.target = buffers.skinnedAddress + static_cast<uint64_t>(job.firstVertex) * VERTEX_BYTES;
        push.vertexCount = job.vertexCount;
        vkCmdPushConstants(commands, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
        vkCmdDispatch(commands, (job.vertexCount + GROUP_SIZE - 1) / GROUP_SIZE, 1, 1);
    }
    VkMemoryBarrier2 memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    memory.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    memory.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    memory.dstStageMask = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT;
    memory.dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_READ_BIT;
    VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.memoryBarrierCount = 1;
    dependency.pMemoryBarriers = &memory;
    vkCmdPipelineBarrier2(commands, &dependency);
}

uint64_t Skinning::bytes() const {
    uint64_t total = 0;
    if (device_ != nullptr) {
        for (const SlotBuffers &slot : slots_) {
            total += device_->bufferBytes(slot.palette) + device_->bufferBytes(slot.skinned);
        }
    }
    return total;
}

} // namespace stok
