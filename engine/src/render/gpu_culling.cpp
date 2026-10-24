#include "render/gpu_culling.hpp"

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

// What shaders/cull.slang reads from the push constants (72 bytes)
struct CullPush {
    uint64_t sources;
    uint64_t draws;
    uint64_t scene;
    uint64_t commands;
    uint64_t counters;
    uint64_t bucketBase;
    uint64_t flags;
    uint32_t count;
    uint32_t flagsEnabled;
    uint32_t pad[2];
};
static_assert(sizeof(CullPush) == 72);

constexpr uint32_t GROUP_SIZE = 64; // numthreads of csCull

bool failWith(std::string *error, const std::string &message) {
    if (error != nullptr) {
        *error = message;
    }
    return false;
}

} // namespace

bool GpuCulling::create(GpuDevice &device, Vfs &vfs, std::string *error) {
    STOK_PROFILE_ZONE("create gpu culling");
    device_ = &device;
    GpuDevice::Impl &gpu = gpuInternal(device);
    std::string readError;
    const std::optional<std::vector<uint8_t>> spirv = vfs.readFile("engine://shaders/cull.spv", &readError);
    if (!spirv) {
        device_ = nullptr;
        return failWith(error, std::format("cannot load shader engine://shaders/cull.spv: {}", readError));
    }
    std::string message;
    module_ = gpu.createShaderModule(spirv->data(), spirv->size(), "cull.spv", message);
    if (module_ == VK_NULL_HANDLE) {
        device_ = nullptr;
        return failWith(error, message);
    }
    const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(CullPush)};
    VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &range;
    if (vkCreatePipelineLayout(gpu.device.device, &layoutInfo, nullptr, &layout_) != VK_SUCCESS) {
        destroy();
        return failWith(error, "cannot create the culling pipeline layout");
    }
    pipeline_ = gpu.createComputePipeline(layout_, module_, "main", "pipeline.cull", message);
    if (pipeline_ == VK_NULL_HANDLE) {
        destroy();
        return failWith(error, message);
    }
    return true;
}

void GpuCulling::destroy() {
    if (device_ == nullptr && module_ == VK_NULL_HANDLE) {
        return;
    }
    if (device_ != nullptr) {
        GpuDevice::Impl &gpu = gpuInternal(*device_);
        for (SlotBuffers &slot : slotBuffers_) {
            for (GpuBufferHandle *handle : {&slot.sources, &slot.bases, &slot.commands, &slot.counters, &slot.flags, &slot.countsHost, &slot.flagsHost}) {
                device_->destroyBuffer(*handle);
            }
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
    table_.clear();
}

GpuBufferHandle GpuCulling::makeBuffer(uint64_t bytes, GpuBufferUsage usage, GpuMemoryLocation location, const char *what, uint32_t slot, VkBuffer *vk,
                                       uint64_t *address) {
    GpuBufferDesc desc;
    desc.size = std::max<uint64_t>(bytes, 256);
    desc.usage = usage;
    desc.location = location;
    desc.tag = GpuMemoryTag::Misc;
    desc.name = std::format("render.cull.{}.{}", what, slot);
    std::string error;
    GpuBufferHandle handle = device_->createBuffer(desc, &error);
    STOK_VERIFY(!handle.isNull(), "cannot create the culling {} buffer: {}", what, error);
    GpuDevice::Impl &gpu = gpuInternal(*device_);
    {
        std::lock_guard lock(gpu.resourceMutex);
        *vk = gpu.buffers.get(handle)->buffer;
    }
    if (address != nullptr) {
        *address = device_->bufferAddress(handle);
    }
    return handle;
}

void GpuCulling::begin(uint32_t slot, uint32_t count) {
    slot_ = slot;
    SlotBuffers &buffers = slotBuffers_[slot];
    lastVisible_ = 0;
    if (buffers.countsPending) { // the frame that used this slot is finished (the renderer waited for its fence)
        GpuDevice::Impl &gpu = gpuInternal(*device_);
        {
            std::lock_guard lock(gpu.resourceMutex);
            vmaInvalidateAllocation(gpu.allocator, gpu.buffers.get(buffers.countsHost)->allocation, 0, buffers.bucketCount * sizeof(uint32_t));
        }
        const auto *counts = static_cast<const uint32_t *>(device_->mappedData(buffers.countsHost));
        for (uint32_t i = 0; i < buffers.bucketCount; ++i) {
            lastVisible_ += counts[i];
        }
        buffers.countsPending = false;
    }
    table_.assign(count, CullSource{});
    for (CullSource &source : table_) {
        source.bucket = NO_BUCKET;
    }
    instances_ = 0;
    bucketCount_ = 0;
}

void GpuCulling::finish(const uint32_t *bucketCapacity, uint32_t bucketCount, bool captureFlags) {
    STOK_PROFILE_ZONE("gpu culling upload");
    STOK_ASSERT(bucketCount <= MAX_BUCKETS, "{} culling buckets, the limit is {}", bucketCount, MAX_BUCKETS);
    SlotBuffers &buffers = slotBuffers_[slot_];
    GpuDevice::Impl &gpu = gpuInternal(*device_);
    bucketCount_ = bucketCount;
    captureFlags_ = captureFlags;
    uint32_t total = 0;
    for (uint32_t i = 0; i < bucketCount; ++i) {
        bases_[i] = total;
        total += bucketCapacity[i];
    }
    instances_ = 0;
    for (const CullSource &source : table_) {
        instances_ += source.bucket != NO_BUCKET ? 1 : 0;
    }
    const uint64_t tableBytes = table_.size() * sizeof(CullSource);
    const uint64_t commandBytes = static_cast<uint64_t>(total) * COMMAND_BYTES;
    const uint64_t flagBytes = table_.size() * sizeof(uint32_t);
    const auto retire = [&](GpuBufferHandle &handle) {
        if (!handle.isNull()) {
            device_->retireBuffer(handle); // the frame that used it may still be in flight
            handle = {};
        }
    };
    if (tableBytes > buffers.sourcesCapacity) {
        retire(buffers.sources);
        buffers.sourcesCapacity = std::max<uint64_t>(tableBytes * 2, 64 * sizeof(CullSource));
        VkBuffer vk = VK_NULL_HANDLE;
        buffers.sources = makeBuffer(buffers.sourcesCapacity, GpuBufferUsage::Storage | GpuBufferUsage::DeviceAddress, GpuMemoryLocation::Upload,
                                     "sources", slot_, &vk, &buffers.sourcesAddress);
        buffers.mirror.clear(); // the new buffer is empty: everything is written
    }
    if (buffers.bases.isNull()) {
        VkBuffer vk = VK_NULL_HANDLE;
        buffers.bases = makeBuffer(MAX_BUCKETS * sizeof(uint32_t), GpuBufferUsage::Storage | GpuBufferUsage::DeviceAddress, GpuMemoryLocation::Upload,
                                   "bases", slot_, &vk, &buffers.basesAddress);
        buffers.counters = makeBuffer(MAX_BUCKETS * sizeof(uint32_t),
                                      GpuBufferUsage::Storage | GpuBufferUsage::DeviceAddress | GpuBufferUsage::Indirect | GpuBufferUsage::TransferDst |
                                          GpuBufferUsage::TransferSrc,
                                      GpuMemoryLocation::Device, "counters", slot_, &buffers.countersVk, &buffers.countersAddress);
        buffers.countsHost = makeBuffer(MAX_BUCKETS * sizeof(uint32_t), GpuBufferUsage::TransferDst, GpuMemoryLocation::Readback, "counts", slot_,
                                        &buffers.countsHostVk, nullptr);
    }
    if (commandBytes > buffers.commandsCapacity) {
        retire(buffers.commands);
        buffers.commandsCapacity = std::max<uint64_t>(commandBytes * 2, 256 * COMMAND_BYTES);
        buffers.commands = makeBuffer(buffers.commandsCapacity, GpuBufferUsage::Storage | GpuBufferUsage::DeviceAddress | GpuBufferUsage::Indirect,
                                      GpuMemoryLocation::Device, "commands", slot_, &buffers.commandsVk, &buffers.commandsAddress);
    }
    if (captureFlags && flagBytes > buffers.flagsCapacity) {
        retire(buffers.flags);
        retire(buffers.flagsHost);
        buffers.flagsCapacity = std::max<uint64_t>(flagBytes * 2, 1024);
        buffers.flags = makeBuffer(buffers.flagsCapacity, GpuBufferUsage::Storage | GpuBufferUsage::DeviceAddress | GpuBufferUsage::TransferSrc,
                                   GpuMemoryLocation::Device, "flags", slot_, &buffers.flagsVk, &buffers.flagsAddress);
        buffers.flagsHost = makeBuffer(buffers.flagsCapacity, GpuBufferUsage::TransferDst, GpuMemoryLocation::Readback, "flagsHost", slot_,
                                       &buffers.flagsHostVk, nullptr);
    }
    buffers.flagsCaptured = captureFlags;

    // the table: only the entries that differ from what the buffer holds
    auto *target = static_cast<CullSource *>(device_->mappedData(buffers.sources));
    if (buffers.mirror.size() != table_.size()) {
        buffers.mirror.resize(table_.size());
        std::memset(buffers.mirror.data(), 0xff, buffers.mirror.size() * sizeof(CullSource)); // matches nothing: every entry is written once
    }
    bool changed = false;
    for (size_t i = 0; i < table_.size(); ++i) {
        if (std::memcmp(&buffers.mirror[i], &table_[i], sizeof(CullSource)) != 0) {
            buffers.mirror[i] = table_[i];
            target[i] = table_[i];
            changed = true;
        }
    }
    auto *bases = static_cast<uint32_t *>(device_->mappedData(buffers.bases));
    std::copy(bases_, bases_ + bucketCount, bases);
    {
        std::lock_guard lock(gpu.resourceMutex);
        if (changed) {
            vmaFlushAllocation(gpu.allocator, gpu.buffers.get(buffers.sources)->allocation, 0, tableBytes);
        }
        vmaFlushAllocation(gpu.allocator, gpu.buffers.get(buffers.bases)->allocation, 0, MAX_BUCKETS * sizeof(uint32_t));
    }
    buffers.bucketCount = bucketCount;
}

void GpuCulling::record(VkCommandBuffer commands, uint64_t drawAddress, uint64_t sceneAddress) {
    STOK_PROFILE_ZONE("gpu culling dispatch");
    SlotBuffers &buffers = slotBuffers_[slot_];
    // the counters start at zero
    vkCmdFillBuffer(commands, buffers.countersVk, 0, MAX_BUCKETS * sizeof(uint32_t), 0);
    {
        VkMemoryBarrier2 memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        memory.srcStageMask = VK_PIPELINE_STAGE_2_CLEAR_BIT;
        memory.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        memory.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        memory.dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
        VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dependency.memoryBarrierCount = 1;
        dependency.pMemoryBarriers = &memory;
        vkCmdPipelineBarrier2(commands, &dependency);
    }
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_);
    CullPush push{};
    push.sources = buffers.sourcesAddress;
    push.draws = drawAddress;
    push.scene = sceneAddress;
    push.commands = buffers.commandsAddress;
    push.counters = buffers.countersAddress;
    push.bucketBase = buffers.basesAddress;
    push.flags = buffers.flagsAddress;
    push.count = static_cast<uint32_t>(table_.size());
    push.flagsEnabled = captureFlags_ ? 1u : 0u;
    vkCmdPushConstants(commands, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
    vkCmdDispatch(commands, (push.count + GROUP_SIZE - 1) / GROUP_SIZE, 1, 1);

    // the lists and counters go to the indirect draws, the counters (and the flags) on to the host
    VkMemoryBarrier2 memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    memory.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    memory.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    memory.dstStageMask = VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_2_COPY_BIT;
    memory.dstAccessMask = VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_2_TRANSFER_READ_BIT;
    VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.memoryBarrierCount = 1;
    dependency.pMemoryBarriers = &memory;
    vkCmdPipelineBarrier2(commands, &dependency);

    const VkBufferCopy counts{0, 0, MAX_BUCKETS * sizeof(uint32_t)};
    vkCmdCopyBuffer(commands, buffers.countersVk, buffers.countsHostVk, 1, &counts);
    if (captureFlags_) {
        const VkBufferCopy flags{0, 0, table_.size() * sizeof(uint32_t)};
        vkCmdCopyBuffer(commands, buffers.flagsVk, buffers.flagsHostVk, 1, &flags);
    }
    VkMemoryBarrier2 toHost{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    toHost.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    toHost.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    toHost.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    toHost.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo hostDependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    hostDependency.memoryBarrierCount = 1;
    hostDependency.pMemoryBarriers = &toHost;
    vkCmdPipelineBarrier2(commands, &hostDependency);
    buffers.countsPending = true;
}

bool GpuCulling::readFlags(uint32_t slot, std::vector<uint8_t> *out) const {
    const SlotBuffers &buffers = slotBuffers_[slot];
    if (!buffers.flagsCaptured || buffers.flagsHost.isNull()) {
        return false;
    }
    GpuDevice::Impl &gpu = gpuInternal(*device_);
    const size_t count = buffers.mirror.size();
    {
        std::lock_guard lock(gpu.resourceMutex);
        vmaInvalidateAllocation(gpu.allocator, gpu.buffers.get(buffers.flagsHost)->allocation, 0, count * sizeof(uint32_t));
    }
    const auto *flags = static_cast<const uint32_t *>(device_->mappedData(buffers.flagsHost));
    out->assign(count, 0);
    for (size_t i = 0; i < count; ++i) {
        (*out)[i] = flags[i] != 0 ? 1 : 0;
    }
    return true;
}

uint64_t GpuCulling::bytes() const {
    uint64_t total = 0;
    if (device_ != nullptr) {
        for (const SlotBuffers &slot : slotBuffers_) {
            for (const GpuBufferHandle *handle : {&slot.sources, &slot.bases, &slot.commands, &slot.counters, &slot.flags, &slot.countsHost, &slot.flagsHost}) {
                total += device_->bufferBytes(*handle);
            }
        }
    }
    return total;
}

} // namespace stok
