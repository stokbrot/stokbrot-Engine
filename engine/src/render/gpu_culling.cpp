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

// What shaders/cull.slang reads from the push constants (96 bytes)
struct CullPush {
    uint64_t sources;
    uint64_t draws;
    uint64_t scene;
    uint64_t commands;
    uint64_t counters;
    uint64_t bucketBase;
    uint64_t flags;
    uint64_t history;
    uint32_t count;
    uint32_t flagsEnabled;
    uint32_t phase;
    uint32_t listOffset;
    uint32_t pyramidWidth;
    uint32_t pyramidHeight;
    uint32_t pyramidLevels;
    uint32_t meshMode;
};
static_assert(sizeof(CullPush) == 96);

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
    VkDevice vk = gpu.device.device;
    const VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo setInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    setInfo.bindingCount = 1;
    setInfo.pBindings = &binding;
    bool ok = vkCreateDescriptorSetLayout(vk, &setInfo, nullptr, &setLayout_) == VK_SUCCESS;
    const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(CullPush)};
    VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layoutInfo.setLayoutCount = 1;
    layoutInfo.pSetLayouts = &setLayout_;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &range;
    ok = ok && vkCreatePipelineLayout(vk, &layoutInfo, nullptr, &layout_) == VK_SUCCESS;
    const VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1};
    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.maxSets = 1;
    poolInfo.poolSizeCount = 1;
    poolInfo.pPoolSizes = &poolSize;
    ok = ok && vkCreateDescriptorPool(vk, &poolInfo, nullptr, &pool_) == VK_SUCCESS;
    if (ok) {
        VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        allocate.descriptorPool = pool_;
        allocate.descriptorSetCount = 1;
        allocate.pSetLayouts = &setLayout_;
        ok = vkAllocateDescriptorSets(vk, &allocate, &pyramidSet_) == VK_SUCCESS;
    }
    if (!ok) {
        destroy();
        return failWith(error, "cannot create the culling pipeline layout");
    }
    pipeline_ = gpu.createComputePipeline(layout_, module_, "csCull", "pipeline.cull", message);
    occludePipeline_ = gpu.createComputePipeline(layout_, module_, "csCullOcclude", "pipeline.cull_occlude", message);
    if (pipeline_ == VK_NULL_HANDLE || occludePipeline_ == VK_NULL_HANDLE) {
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
        device_->destroyBuffer(history_);
        for (const VkPipeline pipeline : {pipeline_, occludePipeline_}) {
            if (pipeline != VK_NULL_HANDLE) {
                vkDestroyPipeline(gpu.device.device, pipeline, nullptr);
            }
        }
        if (pool_ != VK_NULL_HANDLE) {
            vkDestroyDescriptorPool(gpu.device.device, pool_, nullptr);
        }
        if (layout_ != VK_NULL_HANDLE) {
            vkDestroyPipelineLayout(gpu.device.device, layout_, nullptr);
        }
        if (setLayout_ != VK_NULL_HANDLE) {
            vkDestroyDescriptorSetLayout(gpu.device.device, setLayout_, nullptr);
        }
        if (module_ != VK_NULL_HANDLE) {
            vkDestroyShaderModule(gpu.device.device, module_, nullptr);
        }
    }
    history_ = {};
    historyCapacity_ = 0;
    pool_ = VK_NULL_HANDLE;
    setLayout_ = VK_NULL_HANDLE;
    pyramidSet_ = VK_NULL_HANDLE;
    occludePipeline_ = VK_NULL_HANDLE;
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
    lastOccluded_ = 0;
    lastMeshlets_[0] = lastMeshlets_[1] = lastMeshlets_[2] = 0;
    if (buffers.countsPending) { // the frame that used this slot is finished (the renderer waited for its fence)
        GpuDevice::Impl &gpu = gpuInternal(*device_);
        {
            std::lock_guard lock(gpu.resourceMutex);
            vmaInvalidateAllocation(gpu.allocator, gpu.buffers.get(buffers.countsHost)->allocation, 0, COUNTER_WORDS * sizeof(uint32_t));
        }
        const auto *counts = static_cast<const uint32_t *>(device_->mappedData(buffers.countsHost));
        for (uint32_t i = 0; i < buffers.bucketCount; ++i) {
            lastVisible_ += counts[i] + counts[i + MAX_BUCKETS];
        }
        lastOccluded_ = counts[LISTS * MAX_BUCKETS];
        for (uint32_t i = 0; i < 3; ++i) {
            lastMeshlets_[i] = counts[LISTS * MAX_BUCKETS + 1 + i];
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

void GpuCulling::finish(const uint32_t *bucketCapacity, uint32_t bucketCount, bool captureFlags, bool occlusion, bool meshlets) {
    STOK_PROFILE_ZONE("gpu culling upload");
    STOK_ASSERT(bucketCount <= MAX_BUCKETS, "{} culling buckets, the limit is {}", bucketCount, MAX_BUCKETS);
    SlotBuffers &buffers = slotBuffers_[slot_];
    GpuDevice::Impl &gpu = gpuInternal(*device_);
    bucketCount_ = bucketCount;
    captureFlags_ = captureFlags;
    occlusion_ = occlusion;
    meshMode_ = meshlets;
    uint32_t total = 0;
    for (uint32_t i = 0; i < bucketCount; ++i) {
        bases_[i] = total;
        total += bucketCapacity[i];
    }
    totalCommands_ = total;
    instances_ = 0;
    for (const CullSource &source : table_) {
        instances_ += source.bucket != NO_BUCKET ? 1 : 0;
    }
    const uint64_t tableBytes = table_.size() * sizeof(CullSource);
    const uint64_t commandBytes = static_cast<uint64_t>(total) * (occlusion ? LISTS : 1) * COMMAND_BYTES;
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
        buffers.bases = makeBuffer(LISTS * MAX_BUCKETS * sizeof(uint32_t), GpuBufferUsage::Storage | GpuBufferUsage::DeviceAddress,
                                   GpuMemoryLocation::Upload, "bases", slot_, &vk, &buffers.basesAddress);
        buffers.counters = makeBuffer(COUNTER_WORDS * sizeof(uint32_t),
                                      GpuBufferUsage::Storage | GpuBufferUsage::DeviceAddress | GpuBufferUsage::Indirect | GpuBufferUsage::TransferDst |
                                          GpuBufferUsage::TransferSrc,
                                      GpuMemoryLocation::Device, "counters", slot_, &buffers.countersVk, &buffers.countersAddress);
        buffers.countsHost = makeBuffer(COUNTER_WORDS * sizeof(uint32_t), GpuBufferUsage::TransferDst, GpuMemoryLocation::Readback, "counts", slot_,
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
    if (occlusion && tableBytes > historyCapacity_) {
        retire(history_);
        historyCapacity_ = std::max<uint64_t>(tableBytes * 2, 4096);
        history_ = makeBuffer(historyCapacity_, GpuBufferUsage::Storage | GpuBufferUsage::DeviceAddress | GpuBufferUsage::TransferDst,
                              GpuMemoryLocation::Device, "history", 0, &historyVk_, &historyAddress_);
        historyClear_ = true;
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
    for (uint32_t i = 0; i < bucketCount; ++i) {
        bases[i] = bases_[i];
        bases[i + MAX_BUCKETS] = bases_[i] + total;
    }
    {
        std::lock_guard lock(gpu.resourceMutex);
        if (changed) {
            vmaFlushAllocation(gpu.allocator, gpu.buffers.get(buffers.sources)->allocation, 0, tableBytes);
        }
        vmaFlushAllocation(gpu.allocator, gpu.buffers.get(buffers.bases)->allocation, 0, LISTS * MAX_BUCKETS * sizeof(uint32_t));
    }
    buffers.bucketCount = bucketCount;
}

void GpuCulling::setPyramid(VkImageView view, uint32_t width, uint32_t height, uint32_t levels) {
    pyramidWidth_ = width;
    pyramidHeight_ = height;
    pyramidLevels_ = levels;
    if (view == VK_NULL_HANDLE || pyramidSet_ == VK_NULL_HANDLE) {
        return;
    }
    VkDescriptorImageInfo info{VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = pyramidSet_;
    write.dstBinding = 0;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    write.pImageInfo = &info;
    vkUpdateDescriptorSets(gpuInternal(*device_).device.device, 1, &write, 0, nullptr);
}

void GpuCulling::record(VkCommandBuffer commands, uint64_t drawAddress, uint64_t sceneAddress, Phase phase) {
    STOK_PROFILE_ZONE("gpu culling dispatch");
    SlotBuffers &buffers = slotBuffers_[slot_];
    const auto barrier = [&](VkPipelineStageFlags2 srcStage, VkAccessFlags2 srcAccess, VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess) {
        VkMemoryBarrier2 memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        memory.srcStageMask = srcStage;
        memory.srcAccessMask = srcAccess;
        memory.dstStageMask = dstStage;
        memory.dstAccessMask = dstAccess;
        VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dependency.memoryBarrierCount = 1;
        dependency.pMemoryBarriers = &memory;
        vkCmdPipelineBarrier2(commands, &dependency);
    };
    constexpr VkAccessFlags2 STORAGE = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    if (phase != Phase::Occlude) {
        // the counters start at zero; the history (written by the last frame's Occlude phase) is read next
        vkCmdFillBuffer(commands, buffers.countersVk, 0, COUNTER_WORDS * sizeof(uint32_t), 0);
        if (historyClear_ && phase == Phase::Reuse) {
            vkCmdFillBuffer(commands, historyVk_, 0, historyCapacity_, 0);
            historyClear_ = false;
        }
        barrier(VK_PIPELINE_STAGE_2_CLEAR_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_COPY_BIT,
                VK_ACCESS_2_TRANSFER_WRITE_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, STORAGE);
    } else {
        // phase 1's counters and the pyramid
        barrier(VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, STORAGE);
    }
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, phase == Phase::Occlude ? occludePipeline_ : pipeline_);
    if (phase == Phase::Occlude) {
        vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &pyramidSet_, 0, nullptr);
    }
    CullPush push{};
    push.sources = buffers.sourcesAddress;
    push.draws = drawAddress;
    push.scene = sceneAddress;
    push.commands = buffers.commandsAddress;
    push.counters = buffers.countersAddress;
    push.bucketBase = buffers.basesAddress;
    push.flags = buffers.flagsAddress;
    push.history = historyAddress_;
    push.count = static_cast<uint32_t>(table_.size());
    push.flagsEnabled = captureFlags_ ? 1u : 0u;
    push.phase = static_cast<uint32_t>(phase);
    push.listOffset = phase == Phase::Occlude ? MAX_BUCKETS : 0;
    push.pyramidWidth = pyramidWidth_;
    push.pyramidHeight = pyramidHeight_;
    push.pyramidLevels = pyramidLevels_;
    push.meshMode = meshMode_ ? 1u : 0u;
    vkCmdPushConstants(commands, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
    vkCmdDispatch(commands, (push.count + GROUP_SIZE - 1) / GROUP_SIZE, 1, 1);

    if (phase == Phase::Reuse) {
        // the first depth pre-pass draws list 0; the Occlude phase starts with its own barrier
        barrier(VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT,
                VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT);
        return;
    }
    // the lists and counters go to the indirect draws, the counters (and the flags) on to the host
    barrier(VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_2_COPY_BIT,
            VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_2_TRANSFER_READ_BIT);

    const VkBufferCopy counts{0, 0, COUNTER_WORDS * sizeof(uint32_t)};
    vkCmdCopyBuffer(commands, buffers.countersVk, buffers.countsHostVk, 1, &counts);
    if (captureFlags_) {
        const VkBufferCopy flags{0, 0, table_.size() * sizeof(uint32_t)};
        vkCmdCopyBuffer(commands, buffers.flagsVk, buffers.flagsHostVk, 1, &flags);
    }
    barrier(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
    buffers.countsPending = true;
}

void GpuCulling::recordMeshletStatsCopy(VkCommandBuffer commands) {
    SlotBuffers &buffers = slotBuffers_[slot_];
    const auto barrier2 = [&](VkPipelineStageFlags2 srcStage, VkAccessFlags2 srcAccess, VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess) {
        VkMemoryBarrier2 memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        memory.srcStageMask = srcStage;
        memory.srcAccessMask = srcAccess;
        memory.dstStageMask = dstStage;
        memory.dstAccessMask = dstAccess;
        VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dependency.memoryBarrierCount = 1;
        dependency.pMemoryBarriers = &memory;
        vkCmdPipelineBarrier2(commands, &dependency);
    };
    barrier2(VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
    const VkBufferCopy words{(LISTS * MAX_BUCKETS + 1) * sizeof(uint32_t), (LISTS * MAX_BUCKETS + 1) * sizeof(uint32_t), 3 * sizeof(uint32_t)};
    vkCmdCopyBuffer(commands, buffers.countersVk, buffers.countsHostVk, 1, &words);
    barrier2(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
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
        total += device_->bufferBytes(history_);
    }
    return total;
}

} // namespace stok
