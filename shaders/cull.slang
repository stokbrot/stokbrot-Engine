// GPU frustum and occlusion culling (Task 10.3b, 10.4; decisions 083, 084): one thread per instance slot. A slot whose CullSource has a bucket is
// tested with the same oriented-box test as the CPU path (Renderer::Impl::prepareDraws: the mesh's box placed by the draw's model matrix against the
// six planes of the camera's viewProjection, reversed-Z); a visible one appends a VkDrawIndexedIndirectCommand to its bucket's list (firstInstance =
// the slot, which is how the vertex stage finds the instance and the mesh's vertices again). The bucket's counter is the draw count that
// vkCmdDrawIndexedIndirectCount reads, so nothing is drawn for the culled ones and the CPU never sees the result.
//
// phase 0: frustum only, list 0 (render.occlusion off)
// phase 1: frustum and "was drawn last frame" (history), list 0 (the first depth pre-pass)
// phase 2 (csCullOcclude): everything inside the frustum against the depth pyramid of phase 1's depth; the ones not already in list 0 and not hidden
//          go to list 1 (the second depth pre-pass); the history is rewritten with "not hidden"

#include "lib/gpu_records.slang"

struct CullPush {
    CullSource *sources;
    DrawGpu *draws;
    SceneGpu *scene;
    uint *commands;        // 5 words per command: indexCount, instanceCount, firstIndex, vertexOffset, firstInstance
    uint *counters;        // per bucket and list: how many commands the list holds (zeroed before the first dispatch); word 128: slots hidden by phase 2
    uint *bucketBase;      // per bucket and list: the first command of its list in `commands`
    uint *flags;           // per slot: 1 = drawn (written only when flagsEnabled is set; the tests compare it with the CPU path)
    uint *history;         // per slot: 1 = not hidden in the last frame (kept between frames)
    uint count;
    uint flagsEnabled;
    uint phase;
    uint listOffset;       // added to the bucket to find the list's counter and base: 0 for list 0, 64 for list 1
    uint pyramidWidth;
    uint pyramidHeight;
    uint pyramidLevels;
    uint meshMode;         // Task 10.6: 1 = append mesh task commands (groupCountX, 1, 1, slot, 0) instead of indexed ones
};
[[vk::push_constant]] CullPush pc;

[[vk::binding(0, 0)]] Texture2D<float> pyramid; // only csCullOcclude touches it

static const uint HIDDEN_COUNTER = 128;

struct Box {
    float3 center;
    float3 axis0; // the half extents along the model's three axes
    float3 axis1;
    float3 axis2;
};

bool insideFrustum(DrawGpu *draw, CullSource *source, out Box box) {
    const float4x4 viewProj = pc.scene->viewProj;
    const float4 planes[6] = {
        viewProj[3] + viewProj[0], viewProj[3] - viewProj[0], viewProj[3] + viewProj[1],
        viewProj[3] - viewProj[1], viewProj[2],               viewProj[3] - viewProj[2],
    };
    const float3 extent = source->boundsExtent.xyz;
    box.center = mul(draw->model, float4(source->boundsCenter.xyz, 1.0)).xyz;
    box.axis0 = float3(draw->model[0][0], draw->model[1][0], draw->model[2][0]) * extent.x;
    box.axis1 = float3(draw->model[0][1], draw->model[1][1], draw->model[2][1]) * extent.y;
    box.axis2 = float3(draw->model[0][2], draw->model[1][2], draw->model[2][2]) * extent.z;
    bool visible = true;
    for (uint i = 0; i < 6; ++i) {
        const float3 normal = planes[i].xyz;
        const float distance = dot(normal, box.center) + planes[i].w;
        const float reach = abs(dot(normal, box.axis0)) + abs(dot(normal, box.axis1)) + abs(dot(normal, box.axis2));
        if (distance + reach < -1e-4) {
            visible = false;
        }
    }
    return visible;
}

// true when the box is certainly behind what the pyramid holds. A box that reaches the camera plane is never tested.
bool hiddenByPyramid(Box box) {
    const float4x4 viewProj = pc.scene->viewProj;
    float2 low = float2(1e9, 1e9);
    float2 high = float2(-1e9, -1e9);
    float nearest = -1e9; // reversed-Z: the largest depth of the box is its nearest point
    for (uint i = 0; i < 8; ++i) {
        const float3 corner = box.center + ((i & 1) != 0 ? box.axis0 : -box.axis0) + ((i & 2) != 0 ? box.axis1 : -box.axis1) +
                              ((i & 4) != 0 ? box.axis2 : -box.axis2);
        const float4 clip = mul(viewProj, float4(corner, 1.0));
        if (clip.w <= 1e-4) {
            return false;
        }
        const float3 ndc = clip.xyz / clip.w;
        low = min(low, ndc.xy);
        high = max(high, ndc.xy);
        nearest = max(nearest, ndc.z);
    }
    // the projection flips y (Vulkan), so ndc 0..1 after the scale is already the texel row order
    const float2 uvLow = clamp(low * 0.5 + 0.5, 0.0, 1.0);
    const float2 uvHigh = clamp(high * 0.5 + 0.5, 0.0, 1.0);
    const float2 size = float2(pc.pyramidWidth, pc.pyramidHeight);
    const float2 pixels = max((uvHigh - uvLow) * size, 1.0);
    uint level = min((uint)ceil(log2(max(pixels.x, pixels.y))), pc.pyramidLevels - 1);
    int2 minTexel;
    int2 maxTexel;
    while (true) {
        const int2 dims = int2(max(pc.pyramidWidth >> level, 1u), max(pc.pyramidHeight >> level, 1u));
        minTexel = clamp(int2(floor(uvLow * float2(dims))), int2(0, 0), dims - 1);
        maxTexel = clamp(int2(floor(uvHigh * float2(dims))), int2(0, 0), dims - 1);
        if ((maxTexel.x - minTexel.x <= 1 && maxTexel.y - minTexel.y <= 1) || level + 1 >= pc.pyramidLevels) {
            break;
        }
        ++level;
    }
    float farthest = 1.0; // the pyramid keeps the farthest surface of an area
    for (int y = minTexel.y; y <= maxTexel.y; ++y) {
        for (int x = minTexel.x; x <= maxTexel.x; ++x) {
            farthest = min(farthest, pyramid.Load(int3(x, y, (int)level)));
        }
    }
    return nearest * 1.001 < farthest; // a margin of a tenth of a percent: never hide something that only touches
}

void append(uint bucket, CullSource *source, uint slot) {
    const uint list = bucket + pc.listOffset;
    uint index = 0;
    InterlockedAdd(pc.counters[list], 1u, index);
    uint *command = pc.commands + (pc.bucketBase[list] + index) * 5;
    if (pc.meshMode != 0) {
        command[0] = (source->meshletCount + 31u) / 32u; // one task group tests 32 meshlets
        command[1] = 1;
        command[2] = 1;
        command[3] = slot;
        command[4] = 0;
        return;
    }
    command[0] = source->indexCount;
    command[1] = 1;
    command[2] = source->firstIndex;
    command[3] = asuint(source->vertexOffset);
    command[4] = slot;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void csCull(uint3 id : SV_DispatchThreadID) {
    const uint slot = id.x;
    if (slot >= pc.count) {
        return;
    }
    CullSource *source = &pc.sources[slot];
    const uint bucket = source->bucket;
    if (bucket == 0xffffffffu) {
        if (pc.flagsEnabled != 0 && pc.phase == 0) {
            pc.flags[slot] = 0;
        }
        return;
    }
    Box box;
    bool visible = insideFrustum(&pc.draws[slot], source, box);
    if (pc.phase == 1) {
        visible = visible && pc.history[slot] != 0;
    } else if (pc.flagsEnabled != 0) {
        pc.flags[slot] = visible ? 1u : 0u;
    }
    if (visible) {
        append(bucket, source, slot);
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void csCullOcclude(uint3 id : SV_DispatchThreadID) {
    const uint slot = id.x;
    if (slot >= pc.count) {
        return;
    }
    CullSource *source = &pc.sources[slot];
    const uint bucket = source->bucket;
    if (bucket == 0xffffffffu) {
        if (pc.flagsEnabled != 0) {
            pc.flags[slot] = 0;
        }
        return;
    }
    Box box;
    if (!insideFrustum(&pc.draws[slot], source, box)) {
        pc.history[slot] = 0;
        if (pc.flagsEnabled != 0) {
            pc.flags[slot] = 0;
        }
        return;
    }
    const bool drawn = pc.history[slot] != 0; // phase 1 already put it in list 0
    const bool hidden = hiddenByPyramid(box);
    pc.history[slot] = hidden ? 0u : 1u;
    if (pc.flagsEnabled != 0) {
        pc.flags[slot] = (drawn || !hidden) ? 1u : 0u;
    }
    if (hidden && !drawn) {
        uint previous = 0;
        InterlockedAdd(pc.counters[HIDDEN_COUNTER], 1u, previous);
    }
    if (!hidden && !drawn) {
        append(bucket, source, slot);
    }
}
