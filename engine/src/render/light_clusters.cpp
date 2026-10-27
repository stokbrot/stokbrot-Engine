#include "render/light_clusters.hpp"

#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/vfs.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <mutex>

STOK_DECLARE_LOG_CATEGORY(Render)

namespace stok {

namespace {

struct Push { // shaders/light_clusters.slang
    uint64_t scene;
    uint64_t lights;
    uint64_t stats;
    uint32_t lightCount;
    uint32_t pad0;
};
static_assert(sizeof(Push) == 32);

constexpr uint32_t GROUP_SIZE = 64;
constexpr uint32_t STATS_WORDS = 8;

bool failWith(std::string *error, const std::string &message) {
    if (error != nullptr) {
        *error = message;
    }
    return false;
}

} // namespace

bool LightClusters::create(GpuDevice &device, Vfs &vfs, std::string *error) {
    STOK_PROFILE_ZONE("create light clusters");
    device_ = &device;
    GpuDevice::Impl &gpu = gpuInternal(device);
    std::string readError;
    const std::optional<std::vector<uint8_t>> spirv =
        vfs.readFile("engine://shaders/light_clusters.spv", &readError);
    if (!spirv) {
        device_ = nullptr;
        return failWith(
            error,
            std::format("cannot load shader engine://shaders/light_clusters.spv: {}", readError));
    }
    std::string message;
    module_ = gpu.createShaderModule(spirv->data(), spirv->size(), "light_clusters.spv", message);
    if (module_ == VK_NULL_HANDLE) {
        device_ = nullptr;
        return failWith(error, message);
    }
    const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Push)};
    VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &range;
    if (vkCreatePipelineLayout(gpu.device.device, &layoutInfo, nullptr, &layout_) != VK_SUCCESS) {
        destroy();
        return failWith(error, "cannot create the light cluster pipeline layout");
    }
    pipeline_ =
        gpu.createComputePipeline(layout_, module_, "main", "pipeline.light_clusters", message);
    if (pipeline_ == VK_NULL_HANDLE) {
        destroy();
        return failWith(error,
                        message.empty() ? "cannot create the light cluster pipeline" : message);
    }
    STOK_LOG_INFO(Render, "light clusters: {}x{}x{} clusters, up to {} lights each", TILES_X,
                  TILES_Y, SLICES, MAX_PER_CLUSTER);
    return true;
}

void LightClusters::destroy() {
    if (device_ == nullptr) {
        return;
    }
    for (Slot &slot : slots_) {
        device_->destroyBuffer(slot.counts);
        device_->destroyBuffer(slot.indices);
        device_->destroyBuffer(slot.decalCounts);
        device_->destroyBuffer(slot.decalIndices);
        device_->destroyBuffer(slot.stats);
        slot = {};
    }
    bytes_ = 0;
    VkDevice vk = gpuInternal(*device_).device.device;
    if (pipeline_ != VK_NULL_HANDLE) {
        vkDestroyPipeline(vk, pipeline_, nullptr);
        pipeline_ = VK_NULL_HANDLE;
    }
    if (layout_ != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(vk, layout_, nullptr);
        layout_ = VK_NULL_HANDLE;
    }
    if (module_ != VK_NULL_HANDLE) {
        vkDestroyShaderModule(vk, module_, nullptr);
        module_ = VK_NULL_HANDLE;
    }
    device_ = nullptr;
}

bool LightClusters::prepare(uint32_t slotIndex, Addresses *out) {
    STOK_PROFILE_ZONE("prepare light clusters");
    GpuDevice::Impl &gpu = gpuInternal(*device_);
    Slot &slot = slots_[slotIndex];
    if (slot.pending &&
        !slot.stats
             .isNull()) { // the frame that used this slot is finished (beginFrame waited for it)
        {
            std::lock_guard lock(gpu.resourceMutex);
            vmaInvalidateAllocation(gpu.allocator, gpu.buffers.get(slot.stats)->allocation, 0,
                                    STATS_WORDS * sizeof(uint32_t));
        }
        const auto *words = static_cast<const uint32_t *>(device_->mappedData(slot.stats));
        lastCounters_ = {words[0], words[1], words[2], words[3],
                         words[4], words[5], words[6], words[7]};
        slot.pending = false;
    }
    if (slot.counts.isNull()) {
        const auto make = [&](GpuBufferHandle &buffer, uint64_t size, GpuMemoryLocation location,
                              const char *what) {
            GpuBufferDesc desc;
            desc.size = size;
            desc.usage = GpuBufferUsage::Storage | GpuBufferUsage::DeviceAddress;
            desc.location = location;
            desc.tag = GpuMemoryTag::Misc;
            desc.name = std::format("render.light_clusters.{}.{}", what, slotIndex);
            std::string error;
            buffer = device_->createBuffer(desc, &error);
            if (buffer.isNull()) {
                STOK_LOG_ERROR(Render, "cannot create the light cluster {} buffer: {}", what,
                               error);
            }
            return !buffer.isNull();
        };
        const uint64_t countBytes = static_cast<uint64_t>(CLUSTERS) * sizeof(uint32_t);
        const uint64_t indexBytes =
            static_cast<uint64_t>(CLUSTERS) * MAX_PER_CLUSTER * sizeof(uint32_t);
        const uint64_t decalIndexBytes =
            static_cast<uint64_t>(CLUSTERS) * MAX_DECALS_PER_CLUSTER * sizeof(uint32_t);
        if (!make(slot.counts, countBytes, GpuMemoryLocation::Device, "counts") ||
            !make(slot.indices, indexBytes, GpuMemoryLocation::Device, "indices") ||
            !make(slot.decalCounts, countBytes, GpuMemoryLocation::Device, "decal_counts") ||
            !make(slot.decalIndices, decalIndexBytes, GpuMemoryLocation::Device, "decal_indices") ||
            !make(slot.stats, 256, GpuMemoryLocation::Upload, "stats")) {
            device_->destroyBuffer(slot.counts);
            device_->destroyBuffer(slot.indices);
            device_->destroyBuffer(slot.decalCounts);
            device_->destroyBuffer(slot.decalIndices);
            device_->destroyBuffer(slot.stats);
            slot = {};
            return false;
        }
        slot.addresses = {device_->bufferAddress(slot.counts), device_->bufferAddress(slot.indices),
                          device_->bufferAddress(slot.decalCounts),
                          device_->bufferAddress(slot.decalIndices)};
        slot.statsAddress = device_->bufferAddress(slot.stats);
        bytes_ += countBytes * 2 + indexBytes + decalIndexBytes + 256;
    }
    std::memset(device_->mappedData(slot.stats), 0, STATS_WORDS * sizeof(uint32_t));
    {
        std::lock_guard lock(gpu.resourceMutex);
        vmaFlushAllocation(gpu.allocator, gpu.buffers.get(slot.stats)->allocation, 0,
                           STATS_WORDS * sizeof(uint32_t));
    }
    slot.pending = true;
    *out = slot.addresses;
    return true;
}

void LightClusters::record(VkCommandBuffer commands, uint32_t slotIndex, uint64_t sceneAddress,
                           uint64_t lightsAddress, uint32_t lightCount) {
    STOK_PROFILE_ZONE("light clusters");
    const Slot &slot = slots_[slotIndex];
    const Push push{sceneAddress, lightsAddress, slot.statsAddress, lightCount, 0};
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_);
    vkCmdPushConstants(commands, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
    vkCmdDispatch(commands, (CLUSTERS + GROUP_SIZE - 1) / GROUP_SIZE, 1, 1);
    VkMemoryBarrier2 memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    memory.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    memory.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    memory.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                          VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
                          VK_PIPELINE_STAGE_2_HOST_BIT; // + the fog scatter pass (Task 11.10)
    memory.dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.memoryBarrierCount = 1;
    dependency.pMemoryBarriers = &memory;
    vkCmdPipelineBarrier2(commands, &dependency);
}

bool LightClusters::depthRange(const float *m, float *nearOut, float *farOut) {
    // column-major: element (row r, column c) is m[c * 4 + r]. clip.w = W.p + W.w with W = row 3
    // and clip.z = alpha * clip.w + beta (a perspective projection: the depth is linear in 1 / w):
    // alpha = Z.W / |W|^2, beta = Z.w - alpha * W.w. Reversed-Z: depth 1 at near, 0 at far.
    const auto at = [&](int row, int column) { return static_cast<double>(m[column * 4 + row]); };
    const double w2 = at(3, 0) * at(3, 0) + at(3, 1) * at(3, 1) + at(3, 2) * at(3, 2);
    if (w2 < 1e-12) {
        return false; // orthographic: clip.w is constant
    }
    const double alpha = (at(2, 0) * at(3, 0) + at(2, 1) * at(3, 1) + at(2, 2) * at(3, 2)) / w2;
    const double beta = at(2, 3) - alpha * at(3, 3);
    if (!(beta > 0.0) || !(alpha < 1.0)) {
        return false;
    }
    double nearPlane = beta / (1.0 - alpha);
    double farPlane = alpha < -1e-9 ? -beta / alpha : 1000.0; // alpha 0: an infinite far plane
    nearPlane = std::max(nearPlane, 0.01);
    farPlane = std::clamp(
        farPlane, nearPlane * 2.0,
        500.0); // the last slice reaches to infinity: a nearer end only makes the slices finer
    *nearOut = static_cast<float>(nearPlane);
    *farOut = static_cast<float>(farPlane);
    return true;
}

} // namespace stok
