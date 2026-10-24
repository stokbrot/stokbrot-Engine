// GPU frustum culling (Task 10.3b, decision 083): one thread per instance slot. A slot whose CullSource has a bucket is tested with the same
// oriented-box test as the CPU path (Renderer::Impl::prepareDraws: the mesh's box placed by the draw's model matrix against the six planes of the
// camera's viewProjection, reversed-Z); a visible one appends a VkDrawIndexedIndirectCommand to its bucket's list (firstInstance = the slot, which is
// how the vertex stage finds the instance and the mesh's vertices again). The bucket's counter is the draw count that
// vkCmdDrawIndexedIndirectCount reads, so nothing is drawn for the culled ones and the CPU never sees the result.

#include "lib/gpu_records.slang"

struct CullPush {
    CullSource *sources;
    DrawGpu *draws;
    SceneGpu *scene;
    uint *commands;        // 5 words per command: indexCount, instanceCount, firstIndex, vertexOffset, firstInstance
    uint *counters;        // per bucket: how many commands the bucket holds (zeroed before the dispatch)
    uint *bucketBase;      // per bucket: the first command of its list in `commands`
    uint *flags;           // per slot: 1 = visible (written only when flagsEnabled is set; the tests compare it with the CPU path)
    uint count;
    uint flagsEnabled;
    uint pad0;
    uint pad1;
};
[[vk::push_constant]] CullPush pc;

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
        if (pc.flagsEnabled != 0) {
            pc.flags[slot] = 0;
        }
        return;
    }
    DrawGpu *draw = &pc.draws[slot];
    const float4x4 viewProj = pc.scene->viewProj;
    const float4 planes[6] = {
        viewProj[3] + viewProj[0], viewProj[3] - viewProj[0], viewProj[3] + viewProj[1],
        viewProj[3] - viewProj[1], viewProj[2],               viewProj[3] - viewProj[2],
    };
    const float3 extent = source->boundsExtent.xyz;
    const float3 center = mul(draw->model, float4(source->boundsCenter.xyz, 1.0)).xyz;
    // the half extents of the box along the model's three axes (the columns of the matrix, scaled)
    const float3 axis0 = float3(draw->model[0][0], draw->model[1][0], draw->model[2][0]) * extent.x;
    const float3 axis1 = float3(draw->model[0][1], draw->model[1][1], draw->model[2][1]) * extent.y;
    const float3 axis2 = float3(draw->model[0][2], draw->model[1][2], draw->model[2][2]) * extent.z;
    bool visible = true;
    for (uint i = 0; i < 6; ++i) {
        const float3 normal = planes[i].xyz;
        const float distance = dot(normal, center) + planes[i].w;
        const float reach = abs(dot(normal, axis0)) + abs(dot(normal, axis1)) + abs(dot(normal, axis2));
        if (distance + reach < -1e-4) {
            visible = false;
        }
    }
    if (pc.flagsEnabled != 0) {
        pc.flags[slot] = visible ? 1u : 0u;
    }
    if (!visible) {
        return;
    }
    uint index = 0;
    InterlockedAdd(pc.counters[bucket], 1u, index);
    uint *command = pc.commands + (pc.bucketBase[bucket] + index) * 5;
    command[0] = source->indexCount;
    command[1] = 1;
    command[2] = source->firstIndex;
    command[3] = asuint(source->vertexOffset);
    command[4] = slot;
}
