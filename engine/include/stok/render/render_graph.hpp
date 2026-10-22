#pragma once

#include "stok/core/export.hpp"
#include "stok/gpu/gpu_resources.hpp"

#include <cstdint>
#include <string>
#include <vector>

// The render graph planner (Task 5.4b, decision 029). A frame declares its resources and its passes, and for each pass how it uses each
// resource (RgAccess). compile() then
//   - drops passes nobody needs (culling: a pass lives when it is marked `keep`, writes a resource that leaves the graph, or writes one a living
//     pass reads),
//   - orders the rest (declaration order, changed only by explicit after() edges; a cycle is refused),
//   - works out the exact barriers between uses: which earlier accesses to wait for, the layout change, the new access. Nothing is emitted for
//     read-after-read in one layout, and a write waits for every earlier read and write of its resource.
// The planner knows nothing about Vulkan: it produces RgBarrier records in terms of RgAccess, and the renderer turns them into
// VkImageMemoryBarrier2 and friends (engine/src/render/renderer.cpp). It is public only so the unit tests can feed it synthetic graphs;
// nothing outside the renderer should build one (decision 016).
//
// Semantics: the order of declaration defines what each pass sees, like program order: a pass reads what the passes declared before it wrote.
// Resources that live longer than a frame (the render target, a readback buffer) carry their RgState from one frame's compile to the next
// (RgPlan::finalStates); the first use of the next frame then waits for the last use of this one. Transient images are described by a
// GpuImageDesc and cost nothing here: the renderer's pool (render_transients) owns the memory and reuses it frame to frame; no aliasing.

namespace stok {

// How a pass touches a resource. Each value fixes the pipeline stage, the memory access and (for images) the layout.
enum class RgAccess : uint8_t {
    None,         // unused; as a state's layout: the image is in an undefined layout
    ExternalWait, // a semaphore the submit waits for (the acquired swapchain image): all commands wait, no layout
    ColorTarget,  // colour attachment, read and write (clear or load)
    DepthTarget,  // depth attachment, read and write
    SampledRead,  // read-only in a fragment or compute shader (sampled image)
    StorageWrite, // compute shader storage image or buffer, read and write
    TransferSrc,  // copy or blit source
    TransferDst,  // copy or blit destination
    HostRead,     // the CPU reads the buffer afterwards (readback)
    Present,      // the swapchain image goes to the display (final use only)
    Count_
};
STOK_API const char *rgAccessName(RgAccess access);
STOK_API bool rgAccessWrites(RgAccess access);

using RgMask = uint32_t; // a set of RgAccess values, bit (1 << value)
constexpr RgMask rgBit(RgAccess access) { return 1u << static_cast<uint32_t>(access); }

// Abstract pipeline stages (what the translation to VkPipelineStageFlags2 starts from).
enum RgStage : uint32_t {
    RG_STAGE_TRANSFER = 1u << 0,
    RG_STAGE_COLOR_OUTPUT = 1u << 1,
    RG_STAGE_FRAGMENT_TESTS = 1u << 2,
    RG_STAGE_FRAGMENT_SHADER = 1u << 3,
    RG_STAGE_COMPUTE_SHADER = 1u << 4,
    RG_STAGE_HOST = 1u << 5,
    RG_STAGE_ALL = 1u << 6,
};
STOK_API uint32_t rgAccessStages(RgAccess access);

// What the planner knows about a resource between uses; also what a long-lived resource carries from frame to frame.
struct RgState {
    RgAccess layout = RgAccess::None; // the access whose layout the image is in (None = undefined, or a buffer)
    RgMask writes = 0;                // write accesses whose results later uses may still need to wait for
    RgMask reads = 0;                 // read accesses since the last write or barrier that a later write must wait for
    uint32_t visibleStages = 0;       // stages (RgStage) a barrier already made the pending writes visible to
    bool operator==(const RgState &) const = default;
};

using RgResource = uint32_t;
using RgPass = uint32_t;
constexpr RgResource RG_NO_RESOURCE = 0xFFFFFFFFu;

// One barrier in front of a pass (or after the last one, for exports): wait for `srcAccesses` of `resource`, move an image from the layout of
// `srcLayout` (None = contents are discarded, so UNDEFINED) to the layout of `dst`, and make the writes visible to `dst`.
struct RgBarrier {
    RgResource resource = RG_NO_RESOURCE;
    RgAccess srcLayout = RgAccess::None;
    RgMask srcAccesses = 0;
    RgAccess dst = RgAccess::None;
};

struct RgPassPlan {
    RgPass pass = 0;
    std::vector<RgBarrier> barriers; // before the pass
};

struct RgPlan {
    std::vector<RgPassPlan> passes;      // the passes that run, in order
    std::vector<RgBarrier> finalBarriers; // after the last pass: exported resources reach their final access
    std::vector<RgState> finalStates;    // per resource: the state at the end of the frame (the initial state for a resource nobody used)
    int32_t culled = 0;                  // declared passes that do not run
    int32_t barriers = 0;                // barriers in passes and finalBarriers
    int32_t transients = 0;              // transient images used by the passes that run
};

class STOK_API RenderGraph {
  public:
    // A long-lived image or buffer. `initial` is where the last frame left it (a default RgState for a new one). With a `finalAccess` other
    // than None the resource leaves the graph in that access (HostRead for a readback buffer, Present for a swapchain image) and everything
    // that writes it is needed.
    RgResource importImage(const std::string &name, const RgState &initial = {}, RgAccess finalAccess = RgAccess::None);
    RgResource importBuffer(const std::string &name, const RgState &initial = {}, RgAccess finalAccess = RgAccess::None);
    // An image that lives within the frame. `initial` is the state the pooled image was left in by its last user.
    RgResource addTransientImage(const std::string &name, const GpuImageDesc &desc, const RgState &initial = {});

    // `keep`: the pass runs even if nothing reads its results (the main scene pass: the frame always draws).
    RgPass addPass(const std::string &name, bool keep = false);
    // Pass `pass` uses `resource` as `access`. `discard`: the pass overwrites everything (clear, or a full copy), so the old contents
    // are not needed. A resource may be used once per pass.
    void use(RgPass pass, RgResource resource, RgAccess access, bool discard = false);
    // Pass `later` must run after pass `earlier` even though they share no resource.
    void after(RgPass later, RgPass earlier);

    // False and a message for a cycle, an invalid id, or a resource used twice by one pass.
    bool compile(std::string *error);
    const RgPlan &plan() const { return plan_; }

    const std::string &passName(RgPass pass) const { return passes_[pass].name; }
    const std::string &resourceName(RgResource resource) const { return resources_[resource].name; }
    bool isImage(RgResource resource) const { return resources_[resource].image; }
    bool isTransient(RgResource resource) const { return resources_[resource].transient; }
    const GpuImageDesc &transientDesc(RgResource resource) const { return resources_[resource].desc; }
    uint32_t passCount() const { return static_cast<uint32_t>(passes_.size()); }
    uint32_t resourceCount() const { return static_cast<uint32_t>(resources_.size()); }
    void clear(); // forget everything, keep the memory

  private:
    struct Use {
        RgResource resource;
        RgAccess access;
        bool discard;
    };
    struct PassData {
        std::string name;
        bool keep = false;
        std::vector<Use> uses;
        std::vector<RgPass> after;
    };
    struct ResourceData {
        std::string name;
        bool image = true;
        bool transient = false;
        RgState initial;
        RgAccess finalAccess = RgAccess::None;
        GpuImageDesc desc;
    };
    std::vector<PassData> passes_;
    std::vector<ResourceData> resources_;
    RgPlan plan_;
};

} // namespace stok
