// The render graph planner (Task 5.4b): culling, ordering and the exact barriers between the uses of each resource. No Vulkan in here.
#include "stok/render/render_graph.hpp"

#include "stok/core/profile.hpp"

#include <algorithm>
#include <format>
#include <queue>

namespace stok {

const char *rgAccessName(RgAccess access) {
    switch (access) {
    case RgAccess::None: return "none";
    case RgAccess::ExternalWait: return "external_wait";
    case RgAccess::ColorTarget: return "color_target";
    case RgAccess::DepthTarget: return "depth_target";
    case RgAccess::SampledRead: return "sampled_read";
    case RgAccess::StorageWrite: return "storage_write";
    case RgAccess::TransferSrc: return "transfer_src";
    case RgAccess::TransferDst: return "transfer_dst";
    case RgAccess::HostRead: return "host_read";
    case RgAccess::Present: return "present";
    case RgAccess::Count_: break;
    }
    return "invalid";
}

bool rgAccessWrites(RgAccess access) {
    return access == RgAccess::ColorTarget || access == RgAccess::DepthTarget || access == RgAccess::StorageWrite || access == RgAccess::TransferDst;
}

uint32_t rgAccessStages(RgAccess access) {
    switch (access) {
    case RgAccess::ExternalWait: return RG_STAGE_ALL;
    case RgAccess::ColorTarget: return RG_STAGE_COLOR_OUTPUT;
    case RgAccess::DepthTarget: return RG_STAGE_FRAGMENT_TESTS;
    case RgAccess::SampledRead: return RG_STAGE_FRAGMENT_SHADER | RG_STAGE_COMPUTE_SHADER;
    case RgAccess::StorageWrite: return RG_STAGE_COMPUTE_SHADER;
    case RgAccess::TransferSrc:
    case RgAccess::TransferDst: return RG_STAGE_TRANSFER;
    case RgAccess::HostRead: return RG_STAGE_HOST;
    case RgAccess::None:
    case RgAccess::Present:
    case RgAccess::Count_: break;
    }
    return 0;
}

namespace {

// Accesses that put an image into a layout; HostRead and ExternalWait do not.
bool hasLayout(RgAccess access) {
    return access != RgAccess::None && access != RgAccess::ExternalWait && access != RgAccess::HostRead && access != RgAccess::Count_;
}

// Moves `state` past one use and returns the barrier it needs in front of it, if any.
bool applyUse(RgState &state, RgResource resource, RgAccess access, bool discard, bool isImage, RgBarrier *barrier) {
    const bool write = rgAccessWrites(access);
    const uint32_t stages = rgAccessStages(access);
    const bool layoutChange = isImage && hasLayout(access) && state.layout != access;
    // a write waits for every earlier read and write; a read waits for writes that are not yet visible to its stages
    const bool hazard = write ? (state.writes | state.reads) != 0 : (state.writes != 0 && (stages & ~state.visibleStages) != 0);
    const bool needed = layoutChange || hazard;
    if (needed) {
        barrier->resource = resource;
        barrier->srcLayout = (isImage && !discard) ? state.layout : RgAccess::None;
        barrier->srcAccesses = state.writes | state.reads;
        barrier->dst = access;
        if (write) {
            state.writes = 0;
            state.reads = 0;
            state.visibleStages = 0;
        } else {
            state.reads = 0;
            state.visibleStages = layoutChange ? stages : (state.visibleStages | stages); // a layout change restarts visibility
        }
    }
    if (write) {
        state.writes = rgBit(access);
        state.reads = 0;
        state.visibleStages = 0;
    } else {
        state.reads |= rgBit(access);
    }
    if (isImage && hasLayout(access)) {
        state.layout = access;
    }
    return needed;
}

} // namespace

RgResource RenderGraph::importImage(const std::string &name, const RgState &initial, RgAccess finalAccess) {
    ResourceData data;
    data.name = name;
    data.image = true;
    data.initial = initial;
    data.finalAccess = finalAccess;
    resources_.push_back(std::move(data));
    return static_cast<RgResource>(resources_.size() - 1);
}

RgResource RenderGraph::importBuffer(const std::string &name, const RgState &initial, RgAccess finalAccess) {
    ResourceData data;
    data.name = name;
    data.image = false;
    data.initial = initial;
    data.finalAccess = finalAccess;
    resources_.push_back(std::move(data));
    return static_cast<RgResource>(resources_.size() - 1);
}

RgResource RenderGraph::addTransientImage(const std::string &name, const GpuImageDesc &desc, const RgState &initial) {
    ResourceData data;
    data.name = name;
    data.image = true;
    data.transient = true;
    data.initial = initial;
    data.desc = desc;
    resources_.push_back(std::move(data));
    return static_cast<RgResource>(resources_.size() - 1);
}

RgPass RenderGraph::addPass(const std::string &name, bool keep) {
    PassData data;
    data.name = name;
    data.keep = keep;
    passes_.push_back(std::move(data));
    return static_cast<RgPass>(passes_.size() - 1);
}

void RenderGraph::use(RgPass pass, RgResource resource, RgAccess access, bool discard) {
    passes_[pass].uses.push_back({resource, access, discard});
}

void RenderGraph::after(RgPass later, RgPass earlier) { passes_[later].after.push_back(earlier); }

void RenderGraph::clear() {
    passes_.clear();
    resources_.clear();
    plan_ = {};
}

bool RenderGraph::compile(std::string *error) {
    STOK_PROFILE_ZONE("render graph compile");
    auto fail = [&](std::string message) {
        if (error != nullptr) {
            *error = std::move(message);
        }
        return false;
    };
    const uint32_t passCountTotal = passCount();
    plan_ = {};
    plan_.finalStates.reserve(resources_.size());
    for (const ResourceData &resource : resources_) {
        plan_.finalStates.push_back(resource.initial);
    }

    // validate
    for (RgPass p = 0; p < passCountTotal; ++p) {
        const PassData &pass = passes_[p];
        for (size_t i = 0; i < pass.uses.size(); ++i) {
            const Use &use = pass.uses[i];
            if (use.resource >= resources_.size()) {
                return fail(std::format("pass '{}' uses resource {} which does not exist", pass.name, use.resource));
            }
            const ResourceData &resource = resources_[use.resource];
            for (size_t j = 0; j < i; ++j) {
                if (pass.uses[j].resource == use.resource) {
                    return fail(std::format("pass '{}' uses '{}' twice", pass.name, resource.name));
                }
            }
            if (use.access == RgAccess::None || use.access == RgAccess::ExternalWait || use.access >= RgAccess::Count_) {
                return fail(std::format("pass '{}' uses '{}' with the access '{}' which a pass cannot declare", pass.name, resource.name,
                                        rgAccessName(use.access)));
            }
            const bool imageOnly = use.access == RgAccess::ColorTarget || use.access == RgAccess::DepthTarget || use.access == RgAccess::SampledRead ||
                                   use.access == RgAccess::Present;
            if (imageOnly && !resource.image) {
                return fail(std::format("pass '{}' uses the buffer '{}' as {}", pass.name, resource.name, rgAccessName(use.access)));
            }
            if (use.access == RgAccess::HostRead && resource.image) {
                return fail(std::format("pass '{}' reads the image '{}' on the host; copy it to a buffer first", pass.name, resource.name));
            }
            if (use.discard && !rgAccessWrites(use.access)) {
                return fail(std::format("pass '{}' discards '{}' but only reads it", pass.name, resource.name));
            }
        }
        for (const RgPass earlier : pass.after) {
            if (earlier >= passCountTotal || earlier == p) {
                return fail(std::format("pass '{}' is ordered after a pass that does not exist or after itself", pass.name));
            }
        }
    }
    for (const ResourceData &resource : resources_) {
        if (resource.finalAccess != RgAccess::None && (resource.finalAccess == RgAccess::ExternalWait || resource.finalAccess >= RgAccess::Count_)) {
            return fail(std::format("resource '{}' has an invalid final access", resource.name));
        }
    }

    // culling: walk backwards; a pass lives when it must run or writes something needed, and then needs everything it reads
    std::vector<char> needed(resources_.size(), 0);
    for (size_t r = 0; r < resources_.size(); ++r) {
        needed[r] = resources_[r].finalAccess != RgAccess::None ? 1 : 0;
    }
    std::vector<char> live(passCountTotal, 0);
    for (RgPass p = passCountTotal; p-- > 0;) {
        const PassData &pass = passes_[p];
        bool lives = pass.keep;
        for (const Use &use : pass.uses) {
            if (rgAccessWrites(use.access) && needed[use.resource] != 0) {
                lives = true;
            }
        }
        if (!lives) {
            continue;
        }
        live[p] = 1;
        for (const Use &use : pass.uses) {
            const bool reads = !rgAccessWrites(use.access) || !use.discard;
            if (reads) {
                needed[use.resource] = 1;
            }
        }
    }
    for (RgPass p = 0; p < passCountTotal; ++p) {
        plan_.culled += live[p] != 0 ? 0 : 1;
    }

    // ordering: edges between conflicting uses of one resource (in declaration order) and the explicit ones; stable by declaration order
    std::vector<std::vector<RgPass>> successors(passCountTotal);
    std::vector<uint32_t> incoming(passCountTotal, 0);
    auto addEdge = [&](RgPass from, RgPass to) {
        if (std::find(successors[from].begin(), successors[from].end(), to) == successors[from].end()) {
            successors[from].push_back(to);
            ++incoming[to];
        }
    };
    for (RgPass b = 0; b < passCountTotal; ++b) {
        if (live[b] == 0) {
            continue;
        }
        for (const Use &useB : passes_[b].uses) {
            for (RgPass a = 0; a < b; ++a) {
                if (live[a] == 0) {
                    continue;
                }
                for (const Use &useA : passes_[a].uses) {
                    if (useA.resource == useB.resource && (rgAccessWrites(useA.access) || rgAccessWrites(useB.access))) {
                        addEdge(a, b);
                    }
                }
            }
        }
        for (const RgPass earlier : passes_[b].after) {
            if (live[earlier] != 0) {
                addEdge(earlier, b);
            }
        }
    }
    std::vector<RgPass> order;
    {
        std::priority_queue<RgPass, std::vector<RgPass>, std::greater<RgPass>> ready;
        uint32_t liveCount = 0;
        for (RgPass p = 0; p < passCountTotal; ++p) {
            if (live[p] != 0) {
                ++liveCount;
                if (incoming[p] == 0) {
                    ready.push(p);
                }
            }
        }
        while (!ready.empty()) {
            const RgPass p = ready.top();
            ready.pop();
            order.push_back(p);
            for (const RgPass next : successors[p]) {
                if (--incoming[next] == 0) {
                    ready.push(next);
                }
            }
        }
        if (order.size() != liveCount) {
            std::string names;
            for (RgPass p = 0; p < passCountTotal; ++p) {
                if (live[p] != 0 && std::find(order.begin(), order.end(), p) == order.end()) {
                    names += (names.empty() ? "'" : ", '") + passes_[p].name + "'";
                }
            }
            return fail("the render graph has a cycle between the passes " + names);
        }
    }

    // barriers: walk the order with the state of every resource
    std::vector<RgState> states = plan_.finalStates;
    std::vector<char> transientSeen(resources_.size(), 0);
    for (const RgPass p : order) {
        RgPassPlan passPlan;
        passPlan.pass = p;
        for (const Use &use : passes_[p].uses) {
            const ResourceData &resource = resources_[use.resource];
            RgBarrier barrier;
            if (applyUse(states[use.resource], use.resource, use.access, use.discard, resource.image, &barrier)) {
                passPlan.barriers.push_back(barrier);
            }
            if (resource.transient && transientSeen[use.resource] == 0) {
                transientSeen[use.resource] = 1;
                ++plan_.transients;
            }
        }
        plan_.barriers += static_cast<int32_t>(passPlan.barriers.size());
        plan_.passes.push_back(std::move(passPlan));
    }
    // exports: only resources some living pass used move to their final access (an untouched one keeps its state)
    std::vector<char> touched(resources_.size(), 0);
    for (const RgPass p : order) {
        for (const Use &use : passes_[p].uses) {
            touched[use.resource] = 1;
        }
    }
    for (size_t r = 0; r < resources_.size(); ++r) {
        const ResourceData &resource = resources_[r];
        if (resource.finalAccess == RgAccess::None || touched[r] == 0) {
            continue;
        }
        RgBarrier barrier;
        if (applyUse(states[r], static_cast<RgResource>(r), resource.finalAccess, false, resource.image, &barrier)) {
            plan_.finalBarriers.push_back(barrier);
            ++plan_.barriers;
        }
    }
    plan_.finalStates = std::move(states);
    return true;
}

} // namespace stok
