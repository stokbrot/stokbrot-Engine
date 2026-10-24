// The task stage of the meshlet path (Task 10.6, decision 086): the cull pass (cull.slang) appends one mesh task command per visible instance
// (groupCountX = ceil(meshlets / 32), word 3 = the instance slot); this stage tests 32 of its meshlets (frustum with the bounding sphere, backfacing
// with the normal cone) and launches one mesh group (meshlet_mesh.slang) for each survivor.

#include "lib/meshlet_common.slang"

groupshared TaskPayload g_payload;
groupshared uint g_visible;
groupshared uint g_triangles;

static const uint VIEW_FLAG_CONE = 0x200u;
static const uint VIEW_FLAG_COUNT = 0x400u;
static const uint STAT_TESTED = 0;
static const uint STAT_CULLED = 1;
static const uint STAT_TRIANGLES = 2;

float3 columnOf(DrawGpu *draw, uint column) {
    return float3(draw.model[0][column], draw.model[1][column], draw.model[2][column]);
}

bool meshletVisible(DrawGpu *draw, MeshletGpu *meshlet) {
    SceneGpu *scene = pc.scene;
    const float3 axisX = columnOf(draw, 0);
    const float3 axisY = columnOf(draw, 1);
    const float3 axisZ = columnOf(draw, 2);
    const float lengthX = length(axisX);
    const float lengthY = length(axisY);
    const float lengthZ = length(axisZ);
    const float3 center = mul(draw->model, float4(meshlet->sphere.xyz, 1.0)).xyz;
    const float radius = meshlet->sphere.w * max(lengthX, max(lengthY, lengthZ));

    const float4x4 viewProj = scene->viewProj;
    const float4 planes[6] = {
        viewProj[3] + viewProj[0], viewProj[3] - viewProj[0], viewProj[3] + viewProj[1],
        viewProj[3] - viewProj[1], viewProj[2],               viewProj[3] - viewProj[2],
    };
    for (uint i = 0; i < 6; ++i) {
        const float normalLength = length(planes[i].xyz);
        if (dot(planes[i].xyz, center) + planes[i].w < -radius * normalLength - 1e-4) {
            return false;
        }
    }

    // Backfacing: every triangle of the meshlet faces away from the camera when the viewing direction lies within the cone (sin of its half
    // angle plus the angle the sphere covers). Only for a rigid transform that keeps the winding (uniform scale, no mirroring).
    const float4 cone = meshlet->cone;
    const bool rigid = abs(lengthX - lengthY) <= 1e-3 * lengthX && abs(lengthX - lengthZ) <= 1e-3 * lengthX && dot(cross(axisX, axisY), axisZ) > 0.0;
    if ((pc.viewFlags & VIEW_FLAG_CONE) != 0 && rigid && cone.w < 1.0) {
        const float3 n = cone.xyz;
        const float3 axis = normalize(float3(draw->normalMatrix0.x * n.x + draw->normalMatrix1.x * n.y + draw->normalMatrix2.x * n.z,
                                             draw->normalMatrix0.y * n.x + draw->normalMatrix1.y * n.y + draw->normalMatrix2.y * n.z,
                                             draw->normalMatrix0.z * n.x + draw->normalMatrix1.z * n.y + draw->normalMatrix2.z * n.z));
        const float3 toMeshlet = center - scene->cameraExposure.xyz;
        const float distance = length(toMeshlet);
        if (distance > radius && dot(axis, toMeshlet / distance) >= cone.w + radius / distance) {
            return false;
        }
    }
    return true;
}

[shader("amplification")]
[numthreads(32, 1, 1)]
void tsMain(uint tid : SV_GroupIndex, uint3 groupId : SV_GroupID, uint drawId : SV_DrawIndex) {
    const uint slot = pc.meshCommands[(pc.commandBase + drawId) * 5 + 3];
    CullSource *source = &pc.sources[slot];
    const uint local = groupId.x * 32 + tid;
    const bool exists = local < source->meshletCount;
    if (tid == 0) {
        g_visible = 0;
        g_triangles = 0;
        g_payload.slot = slot;
    }
    GroupMemoryBarrierWithGroupSync();
    if (exists) {
        MeshletGpu *meshlet = &pc.meshlets->meshlets[source->meshletFirst + local];
        if (meshletVisible(&pc.draws[slot], meshlet)) {
            uint index = 0;
            InterlockedAdd(g_visible, 1u, index);
            g_payload.meshlets[index] = source->meshletFirst + local;
            uint ignored = 0;
            InterlockedAdd(g_triangles, meshlet->triangleCount, ignored);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (tid == 0 && (pc.viewFlags & VIEW_FLAG_COUNT) != 0) {
        const uint tested = min(32u, source->meshletCount - groupId.x * 32);
        uint ignored = 0;
        InterlockedAdd(pc.meshletStats[STAT_TESTED], tested, ignored);
        InterlockedAdd(pc.meshletStats[STAT_CULLED], tested - g_visible, ignored);
        InterlockedAdd(pc.meshletStats[STAT_TRIANGLES], g_triangles, ignored);
    }
    DispatchMesh(g_visible, 1, 1, g_payload);
}

