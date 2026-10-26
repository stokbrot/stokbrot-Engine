#include "render/particles.hpp"

#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/vfs.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <glm/glm.hpp>
#include <mutex>

STOK_DEFINE_LOG_CATEGORY(ParticlesLog, "particles")

namespace stok {

namespace {

struct EffectGpu { // EffectGpu in shaders/particles.slang
    float lifeSpeed[4];
    float shape[4];
    float look[4];
    float gravity[4];
    float color0[4];
    float color1[4];
};
static_assert(sizeof(EffectGpu) == 96);

struct RequestGpu { // EmitRequest
    float axisX[4];
    float axisY[4];
    float axisZ[4];
    float position[4];
    uint32_t info[4]; // effect, count, first index, seed
};
static_assert(sizeof(RequestGpu) == 80);

constexpr uint32_t PARTICLE_BYTES = 48;
constexpr uint64_t EFFECTS_BYTES = static_cast<uint64_t>(MAX_PARTICLE_EFFECTS) * sizeof(EffectGpu);
constexpr uint64_t UPLOAD_BYTES = EFFECTS_BYTES + static_cast<uint64_t>(MAX_PARTICLE_EMITTERS) * sizeof(RequestGpu);
constexpr uint64_t STATS_BYTES = 64;
constexpr uint64_t CONTROL_BYTES = 64;
constexpr VkShaderStageFlags PUSH_STAGES = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

} // namespace

struct Particles::Push { // ParticlePush in shaders/particles.slang
    uint64_t particles;
    uint64_t freeList;
    uint64_t aliveList;
    uint64_t control;
    uint64_t effects;
    uint64_t requests;
    uint64_t stats;
    uint64_t scene;
    uint32_t capacity;
    uint32_t requestCount;
    uint32_t spawnCount;
    float dt;
    uint32_t mode;
    uint32_t pad[3];
};
static_assert(sizeof(Particles::Push) == 96, "ParticlePush in shaders/particles.slang");

namespace {

bool failWith(std::string *error, const std::string &message) {
    if (error != nullptr) {
        *error = message;
    }
    return false;
}

void memoryBarrier(VkCommandBuffer commands, VkPipelineStageFlags2 srcStage, VkAccessFlags2 srcAccess, VkPipelineStageFlags2 dstStage,
                   VkAccessFlags2 dstAccess) {
    VkMemoryBarrier2 memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    memory.srcStageMask = srcStage;
    memory.srcAccessMask = srcAccess;
    memory.dstStageMask = dstStage;
    memory.dstAccessMask = dstAccess;
    VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.memoryBarrierCount = 1;
    dependency.pMemoryBarriers = &memory;
    vkCmdPipelineBarrier2(commands, &dependency);
}

uint32_t seedOf(uint32_t id, uint32_t effect) {
    return id * 0x9E3779B1u + effect * 0x85EBCA6Bu + 0x27D4EB2Fu;
}

} // namespace

bool Particles::create(GpuDevice &device, Vfs &vfs, VkFormat colorFormat, std::string *error) {
    STOK_PROFILE_ZONE("create particles");
    device_ = &device;
    GpuDevice::Impl &gpu = gpuInternal(device);
    VkDevice vk = gpu.device.device;
    std::string readError;
    const std::optional<std::vector<uint8_t>> spirv = vfs.readFile("engine://shaders/particles.spv", &readError);
    if (!spirv) {
        device_ = nullptr;
        return failWith(error, std::format("cannot load shader engine://shaders/particles.spv: {}", readError));
    }
    std::string message;
    module_ = gpu.createShaderModule(spirv->data(), spirv->size(), "particles.spv", message);
    if (module_ == VK_NULL_HANDLE) {
        device_ = nullptr;
        return failWith(error, message);
    }
    VkDescriptorSetLayoutBinding binding{};
    binding.binding = 0;
    binding.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    binding.descriptorCount = 1;
    binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo setInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    setInfo.bindingCount = 1;
    setInfo.pBindings = &binding;
    bool ok = vkCreateDescriptorSetLayout(vk, &setInfo, nullptr, &setLayout_) == VK_SUCCESS;
    const VkPushConstantRange range{PUSH_STAGES, 0, sizeof(Push)};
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
        ok = vkAllocateDescriptorSets(vk, &allocate, &set_) == VK_SUCCESS;
    }
    if (!ok) {
        destroy();
        return failWith(error, "cannot create the particle descriptors");
    }
    gpu.setObjectName(VK_OBJECT_TYPE_DESCRIPTOR_SET, reinterpret_cast<uint64_t>(set_), "particles.set");
    emitPipeline_ = gpu.createComputePipeline(layout_, module_, "csEmit", "pipeline.particles_emit", message);
    simPipeline_ = gpu.createComputePipeline(layout_, module_, "csSim", "pipeline.particles_sim", message);
    compactPipeline_ = gpu.createComputePipeline(layout_, module_, "csCompact", "pipeline.particles_compact", message);
    GpuGraphicsPipelineDesc desc;
    desc.name = "pipeline.particles";
    desc.layout = layout_;
    desc.vertex = module_;
    desc.fragment = module_;
    desc.colorFormats = {colorFormat};
    desc.cullMode = VK_CULL_MODE_NONE;
    desc.blend = true;
    desc.premultiplied = true;
    drawPipeline_ = gpu.createGraphicsPipeline(desc, message);
    if (emitPipeline_ == VK_NULL_HANDLE || simPipeline_ == VK_NULL_HANDLE || compactPipeline_ == VK_NULL_HANDLE || drawPipeline_ == VK_NULL_HANDLE) {
        destroy();
        return failWith(error, message.empty() ? "cannot create the particle pipelines" : message);
    }
    STOK_LOG_INFO(ParticlesLog, "particles: pool made on first use, up to {} spawns per frame, {} effects, {} emitters", MAX_SPAWN_PER_FRAME, MAX_PARTICLE_EFFECTS,
                  MAX_PARTICLE_EMITTERS);
    return true;
}

void Particles::destroyPool() {
    if (device_ == nullptr) {
        return;
    }
    device_->destroyBuffer(particles_);
    device_->destroyBuffer(freeList_);
    device_->destroyBuffer(aliveList_);
    device_->destroyBuffer(control_);
    particles_ = freeList_ = aliveList_ = control_ = {};
    particlesVk_ = controlVk_ = VK_NULL_HANDLE;
    for (Slot &slot : slots_) {
        device_->destroyBuffer(slot.upload);
        device_->destroyBuffer(slot.stats);
        slot = {};
    }
    capacity_ = 0;
    bytes_ = 0;
}

void Particles::destroy() {
    if (device_ == nullptr) {
        return;
    }
    destroyPool();
    VkDevice vk = gpuInternal(*device_).device.device;
    for (const VkPipeline pipeline : {emitPipeline_, simPipeline_, compactPipeline_, drawPipeline_}) {
        if (pipeline != VK_NULL_HANDLE) {
            vkDestroyPipeline(vk, pipeline, nullptr);
        }
    }
    emitPipeline_ = simPipeline_ = compactPipeline_ = drawPipeline_ = VK_NULL_HANDLE;
    if (pool_ != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(vk, pool_, nullptr);
        pool_ = VK_NULL_HANDLE;
        set_ = VK_NULL_HANDLE;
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
    device_ = nullptr;
}

bool Particles::setDepth(VkImageView depthView, std::string *error) {
    if (device_ == nullptr) {
        return failWith(error, "particles are not created");
    }
    device_->waitIdle(); // a frame in flight may still use the set
    VkDescriptorImageInfo info{VK_NULL_HANDLE, depthView, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = set_;
    write.dstBinding = 0;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    write.pImageInfo = &info;
    vkUpdateDescriptorSets(gpuInternal(*device_).device.device, 1, &write, 0, nullptr);
    return true;
}

void Particles::setEffects(std::span<const ParticleEffect> effects) {
    const size_t count = std::min<size_t>(effects.size(), MAX_PARTICLE_EFFECTS);
    effects_.assign(effects.begin(), effects.begin() + static_cast<std::ptrdiff_t>(count));
}

bool Particles::createPool(uint32_t capacity) {
    STOK_PROFILE_ZONE("create particle pool");
    GpuDevice::Impl &gpu = gpuInternal(*device_);
    const auto make = [&](GpuBufferHandle &buffer, uint64_t size, GpuBufferUsage usage, GpuMemoryLocation location, const char *what, uint64_t *address) {
        GpuBufferDesc desc;
        desc.size = size;
        desc.usage = usage;
        desc.location = location;
        desc.tag = GpuMemoryTag::Misc;
        desc.name = std::format("render.particles.{}", what);
        std::string error;
        buffer = device_->createBuffer(desc, &error);
        if (buffer.isNull()) {
            STOK_LOG_ERROR(ParticlesLog, "cannot create the particle {} buffer: {}", what, error);
            return false;
        }
        if (address != nullptr) {
            *address = device_->bufferAddress(buffer);
        }
        return true;
    };
    const GpuBufferUsage storage = GpuBufferUsage::Storage | GpuBufferUsage::DeviceAddress;
    const bool ok = make(particles_, static_cast<uint64_t>(capacity) * PARTICLE_BYTES, storage | GpuBufferUsage::TransferDst, GpuMemoryLocation::Device,
                         "pool", &particlesAddress_) &&
                    make(freeList_, static_cast<uint64_t>(capacity) * sizeof(uint32_t), storage, GpuMemoryLocation::Device, "free_list", &freeAddress_) &&
                    make(aliveList_, static_cast<uint64_t>(capacity) * sizeof(uint32_t), storage, GpuMemoryLocation::Device, "alive_list", &aliveAddress_) &&
                    make(control_, CONTROL_BYTES, storage | GpuBufferUsage::Indirect | GpuBufferUsage::TransferDst, GpuMemoryLocation::Device, "control",
                         &controlAddress_);
    if (!ok) {
        destroyPool();
        return false;
    }
    {
        std::lock_guard lock(gpu.resourceMutex);
        particlesVk_ = gpu.buffers.get(particles_)->buffer;
        controlVk_ = gpu.buffers.get(control_)->buffer;
    }
    capacity_ = capacity;
    bytes_ = static_cast<uint64_t>(capacity) * (PARTICLE_BYTES + 2 * sizeof(uint32_t)) + CONTROL_BYTES;
    needsInit_ = true;
    STOK_LOG_INFO(ParticlesLog, "particle pool: {} particles, {:.2f} MiB", capacity, static_cast<double>(bytes_) / (1024.0 * 1024.0));
    return true;
}

bool Particles::createSlot(uint32_t slotIndex) {
    Slot &slot = slots_[slotIndex];
    const auto make = [&](GpuBufferHandle &buffer, uint64_t size, const char *what, uint64_t *address) {
        GpuBufferDesc desc;
        desc.size = size;
        desc.usage = GpuBufferUsage::Storage | GpuBufferUsage::DeviceAddress;
        desc.location = GpuMemoryLocation::Upload;
        desc.tag = GpuMemoryTag::Misc;
        desc.name = std::format("render.particles.{}.{}", what, slotIndex);
        std::string error;
        buffer = device_->createBuffer(desc, &error);
        if (buffer.isNull()) {
            STOK_LOG_ERROR(ParticlesLog, "cannot create the particle {} buffer: {}", what, error);
            return false;
        }
        *address = device_->bufferAddress(buffer);
        return true;
    };
    if (!make(slot.upload, UPLOAD_BYTES, "upload", &slot.uploadAddress) || !make(slot.stats, STATS_BYTES, "stats", &slot.statsAddress)) {
        device_->destroyBuffer(slot.upload);
        device_->destroyBuffer(slot.stats);
        slot = {};
        return false;
    }
    std::memset(device_->mappedData(slot.upload), 0, UPLOAD_BYTES);
    std::memset(device_->mappedData(slot.stats), 0, STATS_BYTES);
    bytes_ += UPLOAD_BYTES + STATS_BYTES;
    return true;
}

bool Particles::prepare(uint32_t slotIndex, bool active, uint32_t capacity, float dt, std::span<const RenderParticleEmitter> emitters) {
    STOK_PROFILE_ZONE("prepare particles");
    GpuDevice::Impl &gpu = gpuInternal(*device_);
    Slot &slot = slots_[slotIndex];
    if (slot.pending && !slot.stats.isNull()) { // the frame that used this slot is finished (beginFrame waited for it)
        {
            std::lock_guard lock(gpu.resourceMutex);
            vmaInvalidateAllocation(gpu.allocator, gpu.buffers.get(slot.stats)->allocation, 0, 4 * sizeof(uint32_t));
        }
        const auto *words = static_cast<const uint32_t *>(device_->mappedData(slot.stats));
        lastCounters_ = {words[0], words[1], words[2], words[3], slot.expectedAtFrame, true};
        slot.pending = false;
    }
    activeThisFrame_ = false;
    requestCount_ = spawnCount_ = spawnCapped_ = 0;
    if (!active) {
        if (capacity_ != 0) { // the pool restarts empty with the next active frame
            states_.clear();
            batches_.clear();
            expectedAlive_ = 0;
            exactModel_ = true;
            lastCounters_ = {};
            needsInit_ = true;
            for (Slot &other : slots_) {
                other.pending = false;
            }
        }
        return true;
    }
    capacity = std::clamp(capacity, MIN_CAPACITY, MAX_CAPACITY);
    if (capacity != capacity_) {
        if (capacity_ != 0) {
            device_->waitIdle();
            destroyPool();
        }
        states_.clear();
        batches_.clear();
        expectedAlive_ = 0;
        exactModel_ = true;
        lastCounters_ = {};
        if (!createPool(capacity)) {
            return false;
        }
    }
    if (slot.upload.isNull() && !createSlot(slotIndex)) {
        return false;
    }
    ++prepareCount_;
    dt_ = std::clamp(dt, 0.0f, 0.25f);

    // the table of effects
    auto *effectsOut = static_cast<EffectGpu *>(device_->mappedData(slot.upload));
    for (size_t i = 0; i < effects_.size(); ++i) {
        const ParticleEffect &e = effects_[i];
        EffectGpu &g = effectsOut[i];
        const float lifeMax = std::max(e.lifetime[1], e.lifetime[0]);
        const float speedMax = std::max(e.speed[1], e.speed[0]);
        const float values[6][4] = {{e.lifetime[0], lifeMax, e.speed[0], speedMax},
                                    {e.coneAngle, e.radius, e.drag, e.softness},
                                    {e.size[0], e.size[1], e.stretch, e.spin},
                                    {e.gravity[0], e.gravity[1], e.gravity[2], e.additive ? 1.0f : 0.0f},
                                    {e.color0[0], e.color0[1], e.color0[2], e.color0[3]},
                                    {e.color1[0], e.color1[1], e.color1[2], e.color1[3]}};
        std::memcpy(&g, values, sizeof(g));
    }
    effectsUploaded_ = static_cast<uint32_t>(effects_.size());

    // the spawns: a burst when an emitter first appears, then rate * dt (the remainder carries over)
    auto *requestsOut = reinterpret_cast<RequestGpu *>(static_cast<uint8_t *>(device_->mappedData(slot.upload)) + EFFECTS_BYTES);
    const size_t emitterCount = std::min<size_t>(emitters.size(), MAX_PARTICLE_EMITTERS);
    int64_t room = static_cast<int64_t>(capacity_) - expectedAlive_;
    std::vector<Batch> fresh;
    for (size_t i = 0; i < emitterCount; ++i) {
        const RenderParticleEmitter &emitter = emitters[i];
        if (emitter.effect >= effects_.size()) {
            continue;
        }
        const ParticleEffect &effect = effects_[emitter.effect];
        const auto [it, inserted] = states_.try_emplace(emitter.id);
        EmitterState &state = it->second;
        state.seen = prepareCount_;
        state.accumulator += std::max(0.0f, effect.rate * emitter.rateScale) * dt_;
        const float whole = std::floor(state.accumulator);
        state.accumulator -= whole;
        uint64_t count = static_cast<uint64_t>(whole) + (inserted ? effect.burst : 0u);
        if (count == 0) {
            continue;
        }
        if (spawnCount_ + count > MAX_SPAWN_PER_FRAME) {
            const uint64_t kept = MAX_SPAWN_PER_FRAME - spawnCount_;
            spawnCapped_ += static_cast<uint32_t>(count - kept);
            count = kept;
            if (count == 0) {
                continue;
            }
        }
        RequestGpu &out = requestsOut[requestCount_++];
        glm::vec3 axes[3];
        for (int k = 0; k < 3; ++k) {
            axes[k] = glm::vec3(emitter.model[k * 4], emitter.model[k * 4 + 1], emitter.model[k * 4 + 2]);
            const float length = glm::length(axes[k]);
            axes[k] = length > 1e-6f ? axes[k] / length : glm::vec3(k == 0, k == 1, k == 2);
        }
        std::memcpy(out.axisX, &axes[0], sizeof(glm::vec3));
        std::memcpy(out.axisY, &axes[1], sizeof(glm::vec3));
        std::memcpy(out.axisZ, &axes[2], sizeof(glm::vec3));
        out.axisX[3] = out.axisY[3] = out.axisZ[3] = 0.0f;
        out.position[0] = emitter.model[12];
        out.position[1] = emitter.model[13];
        out.position[2] = emitter.model[14];
        out.position[3] = 1.0f;
        out.info[0] = emitter.effect;
        out.info[1] = static_cast<uint32_t>(count);
        out.info[2] = state.counter;
        out.info[3] = seedOf(emitter.id, emitter.effect);
        state.counter += static_cast<uint32_t>(count);
        spawnCount_ += static_cast<uint32_t>(count);
        // the model: the pool's room is taken request by request, like the GPU threads take the free list
        const int64_t take = std::min<int64_t>(static_cast<int64_t>(count), std::max<int64_t>(room, 0));
        room -= take;
        if (take > 0) {
            Batch batch;
            batch.count = static_cast<uint32_t>(take);
            batch.age = 0.0f;
            batch.life = std::max(effect.lifetime[0], 0.001f);
            if (effect.lifetime[1] != effect.lifetime[0]) {
                exactModel_ = false;
                batch.life = std::max(effect.lifetime[0] + (std::max(effect.lifetime[1], effect.lifetime[0]) - effect.lifetime[0]) * 0.5f, 0.001f);
            }
            fresh.push_back(batch);
        }
    }
    for (auto it = states_.begin(); it != states_.end();) { // an emitter that was not listed is gone
        it = it->second.seen == prepareCount_ ? std::next(it) : states_.erase(it);
    }
    batches_.insert(batches_.end(), fresh.begin(), fresh.end());
    expectedAlive_ = 0;
    size_t kept = 0;
    for (Batch &batch : batches_) { // the sim ages every particle, the new ones too
        batch.age += dt_;
        if (batch.age < batch.life) {
            expectedAlive_ += batch.count;
            batches_[kept++] = batch;
        }
    }
    batches_.resize(kept);
    if (batches_.empty()) {
        exactModel_ = true;
    }
    if (device_ != nullptr) {
        void *statsOut = device_->mappedData(slot.stats); // takes the resource mutex itself: not under our lock
        std::lock_guard lock(gpu.resourceMutex);
        vmaFlushAllocation(gpu.allocator, gpu.buffers.get(slot.upload)->allocation, 0, UPLOAD_BYTES);
        std::memset(statsOut, 0, 4 * sizeof(uint32_t));
        vmaFlushAllocation(gpu.allocator, gpu.buffers.get(slot.stats)->allocation, 0, 4 * sizeof(uint32_t));
    }
    slot.pending = true;
    slot.expectedAtFrame = exactModel_ ? expectedAlive_ : -1;
    spawnedTotal_ += spawnCount_;
    activeThisFrame_ = true;
    return true;
}

void Particles::recordSim(VkCommandBuffer commands, uint32_t slotIndex, uint64_t sceneAddress) {
    STOK_PROFILE_ZONE("particles sim");
    const Slot &slot = slots_[slotIndex];
    Push push{};
    push.particles = particlesAddress_;
    push.freeList = freeAddress_;
    push.aliveList = aliveAddress_;
    push.control = controlAddress_;
    push.effects = slot.uploadAddress;
    push.requests = slot.uploadAddress + EFFECTS_BYTES;
    push.stats = slot.statsAddress;
    push.scene = sceneAddress;
    push.capacity = capacity_;
    push.requestCount = requestCount_;
    push.spawnCount = spawnCount_;
    push.dt = dt_;
    push.mode = 0;
    vkCmdPushConstants(commands, layout_, PUSH_STAGES, 0, sizeof(push), &push);
    constexpr VkPipelineStageFlags2 COMPUTE = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    constexpr VkAccessFlags2 STORAGE = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    // the previous frame's draw read the pool and the lists; its writes (and the host's reads of the counters) are done before we write
    memoryBarrier(commands, COMPUTE | VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT |
                                VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                  VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT, COMPUTE | VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                  STORAGE | VK_ACCESS_2_TRANSFER_WRITE_BIT);
    if (needsInit_) { // an empty pool: every slot free
        vkCmdFillBuffer(commands, particlesVk_, 0, VK_WHOLE_SIZE, 0);
        vkCmdFillBuffer(commands, controlVk_, 0, VK_WHOLE_SIZE, 0);
        memoryBarrier(commands, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, COMPUTE, STORAGE);
        vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, compactPipeline_);
        vkCmdDispatch(commands, 1, 1, 1);
        memoryBarrier(commands, COMPUTE, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, COMPUTE, STORAGE);
        needsInit_ = false;
    }
    if (spawnCount_ > 0) {
        vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, emitPipeline_);
        vkCmdDispatch(commands, (spawnCount_ + 63) / 64, 1, 1);
        memoryBarrier(commands, COMPUTE, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, COMPUTE, STORAGE);
    }
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, simPipeline_);
    vkCmdDispatch(commands, (capacity_ + 63) / 64, 1, 1);
    memoryBarrier(commands, COMPUTE, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, COMPUTE, STORAGE);
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, compactPipeline_);
    vkCmdDispatch(commands, 1, 1, 1);
    memoryBarrier(commands, COMPUTE, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                  VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_2_HOST_BIT,
                  VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_2_HOST_READ_BIT);
    ++frames_;
}

void Particles::recordDraw(VkCommandBuffer commands, uint32_t slotIndex, uint64_t sceneAddress, VkImageView target, uint32_t width, uint32_t height,
                           bool debugView) {
    STOK_PROFILE_ZONE("particles draw");
    const Slot &slot = slots_[slotIndex];
    VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    color.imageView = target;
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
    rendering.renderArea = {{0, 0}, {width, height}};
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachments = &color;
    vkCmdBeginRendering(commands, &rendering);
    const VkViewport viewport{0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f};
    const VkRect2D scissor{{0, 0}, {width, height}};
    vkCmdSetViewport(commands, 0, 1, &viewport);
    vkCmdSetScissor(commands, 0, 1, &scissor);
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, drawPipeline_);
    vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &set_, 0, nullptr);
    Push push{};
    push.particles = particlesAddress_;
    push.freeList = freeAddress_;
    push.aliveList = aliveAddress_;
    push.control = controlAddress_;
    push.effects = slot.uploadAddress;
    push.requests = slot.uploadAddress + EFFECTS_BYTES;
    push.stats = slot.statsAddress;
    push.scene = sceneAddress;
    push.capacity = capacity_;
    push.requestCount = requestCount_;
    push.spawnCount = spawnCount_;
    push.dt = dt_;
    push.mode = debugView ? 1u : 0u;
    vkCmdPushConstants(commands, layout_, PUSH_STAGES, 0, sizeof(push), &push);
    vkCmdDrawIndirect(commands, controlVk_, 0, 1, 16);
    vkCmdEndRendering(commands);
}

} // namespace stok
