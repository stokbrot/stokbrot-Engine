#pragma once

// Task 11.6 (decision 097): GPU particles. One pool of particles in video memory plus a free list and an alive list; the graph pass `particles_sim`
// (shaders/particles.slang: csEmit, csSim, csCompact) spawns, ages and compacts them, the graph pass `particles` draws the alive list with one indirect
// draw of camera-facing billboards into the HDR scene target after the opaque scene. This class owns the buffers, the pipelines and the CPU side of the
// emission (which emitter spawns how many particles this frame: a rate accumulator per emitter and a burst when it first appears), and it keeps the
// model of how many particles must be alive (exact when the effect's lifetime is one value) next to the GPU's own count, read two frames late like the
// light cluster counters. The renderer declares the passes to the render graph. Internal to engine/src/render/.

#include "gpu/gpu_device_impl.hpp"
#include "stok/render/renderer.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace stok {

class Vfs;

class Particles {
  public:
    static constexpr uint32_t MIN_CAPACITY = 64;
    static constexpr uint32_t MAX_CAPACITY = 131072;
    static constexpr uint32_t MAX_SPAWN_PER_FRAME = 65536;

    struct Counters { // what the GPU counted in one frame (stats words of csCompact)
        uint32_t alive = 0;
        uint32_t free = 0;
        uint32_t dropped = 0; // spawns that found the pool full
        uint32_t spawned = 0;
        int64_t expected = -1; // the CPU model's alive count for the same frame (-1: not exact, an effect with a range of lifetimes is in the pool)
        bool valid = false;
    };

    // The pipelines are made here, the buffers when the first emitter appears.
    bool create(GpuDevice &device, Vfs &vfs, VkFormat colorFormat, std::string *error);
    void destroy(); // the GPU is idle
    bool created() const { return device_ != nullptr; }
    // Points the soft-fade at the depth buffer (waits for the GPU); call after every resize of the scene target.
    bool setDepth(VkImageView depthView, std::string *error);

    void setEffects(std::span<const ParticleEffect> effects);

    // Plans the frame: the spawns of every emitter, the upload for the slot, the counters of the slot's previous use (into lastCounters()). With
    // `active` false the pool is forgotten (it restarts empty when the next active frame comes). False when the pool cannot be made.
    bool prepare(uint32_t slot, bool active, uint32_t capacity, float dt, std::span<const RenderParticleEmitter> emitters);
    // The compute passes: spawn, simulate, compact; leaves the alive list ready for the draw.
    void recordSim(VkCommandBuffer commands, uint32_t slot, uint64_t sceneAddress);
    // The draw, into `target` (RGBA16F, in COLOR_ATTACHMENT layout, kept as it is); the depth view is in DEPTH_STENCIL_READ_ONLY layout.
    // debugView: every quad adds a flat colour (overdraw).
    void recordDraw(VkCommandBuffer commands, uint32_t slot, uint64_t sceneAddress, VkImageView target, uint32_t width, uint32_t height, bool debugView);

    const Counters &lastCounters() const { return lastCounters_; }
    uint64_t bytes() const { return bytes_; }
    uint32_t capacity() const { return capacity_; }
    uint32_t emitterCount() const { return static_cast<uint32_t>(states_.size()); }
    uint32_t spawnRequested() const { return spawnCount_; }       // this frame's spawns asked for (before the pool's room)
    uint32_t spawnCapped() const { return spawnCapped_; }         // asked for but cut by MAX_SPAWN_PER_FRAME / MAX_PARTICLE_EMITTERS this frame
    int64_t expectedAlive() const { return exactModel_ ? expectedAlive_ : -1; }
    int64_t framesRun() const { return frames_; }
    int64_t spawnedTotal() const { return spawnedTotal_; }
    bool active() const { return activeThisFrame_; }
    // particles are in flight (the CPU model or the GPU's last count says so): the pool keeps running without emitters
    bool busy() const { return expectedAlive_ > 0 || (lastCounters_.valid && lastCounters_.alive > 0); }
    size_t effectCount() const { return effects_.size(); }

  private:
    struct EmitterState {
        float accumulator = 0.0f;
        uint32_t counter = 0; // particles spawned so far (the RNG index of the next)
        uint32_t seen = 0;    // the prepare() that last saw it
    };
    struct Batch { // particles spawned in one frame by one request, for the CPU model
        uint32_t count = 0;
        float age = 0.0f;
        float life = 0.0f;
    };
    struct Slot {
        GpuBufferHandle upload; // effect table, then the requests
        GpuBufferHandle stats;
        uint64_t uploadAddress = 0;
        uint64_t statsAddress = 0;
        int64_t expectedAtFrame = -1;
        bool pending = false;
    };
  public:
    struct Push; // shaders/particles.slang ParticlePush

  private:

    bool createPool(uint32_t capacity);
    void destroyPool();
    bool createSlot(uint32_t slot);

    GpuDevice *device_ = nullptr;
    VkShaderModule module_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkDescriptorSet set_ = VK_NULL_HANDLE;
    VkPipeline emitPipeline_ = VK_NULL_HANDLE;
    VkPipeline simPipeline_ = VK_NULL_HANDLE;
    VkPipeline compactPipeline_ = VK_NULL_HANDLE;
    VkPipeline drawPipeline_ = VK_NULL_HANDLE;

    // the pool
    uint32_t capacity_ = 0;
    GpuBufferHandle particles_, freeList_, aliveList_, control_;
    VkBuffer particlesVk_ = VK_NULL_HANDLE;
    VkBuffer controlVk_ = VK_NULL_HANDLE;
    uint64_t particlesAddress_ = 0, freeAddress_ = 0, aliveAddress_ = 0, controlAddress_ = 0;
    uint64_t bytes_ = 0;
    bool needsInit_ = true;
    std::array<Slot, GpuDevice::FRAMES_IN_FLIGHT> slots_;

    // the frame
    std::vector<ParticleEffect> effects_;
    std::unordered_map<uint32_t, EmitterState> states_;
    uint32_t prepareCount_ = 0;
    uint32_t requestCount_ = 0;
    uint32_t spawnCount_ = 0;
    uint32_t spawnCapped_ = 0;
    float dt_ = 0.0f;
    bool activeThisFrame_ = false;
    uint32_t effectsUploaded_ = 0;

    // the CPU model of the alive count
    std::vector<Batch> batches_;
    int64_t expectedAlive_ = 0;
    bool exactModel_ = true;

    Counters lastCounters_;
    int64_t frames_ = 0;
    int64_t spawnedTotal_ = 0;
};

} // namespace stok
