// Clustered lights (Task 11.4, decision 095): one thread per cluster of a froxel grid (tiles x tiles y x slices, 16 x 9 x 24) in the camera's view.
// The slices are exponential in view depth between SceneGpu::clusterParams near and far (the first reaches down to 0, the last up to infinity, and
// the tiles at the edge of the screen reach out to infinity, so a fragment is never outside its cluster). A cluster is a convex wedge of six planes
// (four through the camera from the rows of viewProjNoJitter, two on the depth w = Wrow.p); a light is listed when its sphere (the range) touches it.
// Spot lights use the sphere too. Directional lights and lights without a range are in every cluster and come first, so the cap never drops them.
// The lit shader (pbr.slang) finds its cluster from the world position with the same matrix and reads the list. The cap is MAX_PER_CLUSTER lights
// per cluster; the lights over it are not listed and are counted (stats word 0).
// Task 11.5 (decision 096): the same threads list the decals (SceneGpu::decals, by their bounding sphere) in a second set of lists, MAX_DECALS_PER_CLUSTER each;
// nothing is written for them when the frame has no decal.

#include "lib/gpu_records.slang"

struct ClusterPush {
    SceneGpu *scene;
    LightGpu *lights;
    Atomic<uint> *stats; // 0: lights dropped by the cap, 1: most lights wanted by one cluster, 2: clusters with a light, 3: entries written; 4..7: the same for decals
    uint lightCount;
    uint pad0;
};
[[vk::push_constant]] ClusterPush pc;

static const uint MAX_PER_CLUSTER = 64;
static const uint MAX_DECALS_PER_CLUSTER = 16;
static const float PADDING = 0.02; // metres added to every range: the fragment's interpolated position and the plane maths round differently

// signed distance of p from the plane (normal xyz, offset w); the normal is normalised by the caller
float planeDistance(float4 plane, float3 p) {
    return dot(plane.xyz, p) + plane.w;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void csBuild(uint3 id : SV_DispatchThreadID) {
    SceneGpu *scene = pc.scene;
    const uint tilesX = scene->clusterGrid.x;
    const uint tilesY = scene->clusterGrid.y;
    const uint slices = scene->clusterGrid.z;
    if (id.x >= tilesX * tilesY * slices) {
        return;
    }
    const uint cx = id.x % tilesX;
    const uint cy = (id.x / tilesX) % tilesY;
    const uint cz = id.x / (tilesX * tilesY);
    const float4x4 viewProj = scene->viewProjNoJitter;

    float4 planes[6];
    for (uint k = 0; k < 6; ++k) {
        planes[k] = float4(0.0, 0.0, 0.0, 0.0);
    }
    uint planeCount = 0;
    const float x0 = float(cx) / float(tilesX) * 2.0 - 1.0;
    const float x1 = float(cx + 1) / float(tilesX) * 2.0 - 1.0;
    const float y0 = float(cy) / float(tilesY) * 2.0 - 1.0;
    const float y1 = float(cy + 1) / float(tilesY) * 2.0 - 1.0;
    if (cx > 0) {
        float4 plane = viewProj[0] - x0 * viewProj[3];
        planes[planeCount++] = plane / length(plane.xyz);
    }
    if (cx + 1 < tilesX) {
        float4 plane = x1 * viewProj[3] - viewProj[0];
        planes[planeCount++] = plane / length(plane.xyz);
    }
    if (cy > 0) {
        float4 plane = viewProj[1] - y0 * viewProj[3];
        planes[planeCount++] = plane / length(plane.xyz);
    }
    if (cy + 1 < tilesY) {
        float4 plane = y1 * viewProj[3] - viewProj[1];
        planes[planeCount++] = plane / length(plane.xyz);
    }
    // the depth slab: w = view depth = dot(Wrow.xyz, p) + Wrow.w
    const float4 wRow = viewProj[3];
    const float wLength = length(wRow.xyz);
    const float near = scene->clusterParams.x;
    const float perSlice = 1.0 / scene->clusterParams.z; // ln(far / near) / slices
    if (cz > 0) {
        float4 plane = wRow - float4(0.0, 0.0, 0.0, near * exp(float(cz) * perSlice));
        planes[planeCount++] = plane / wLength;
    }
    if (cz + 1 < slices) {
        float4 plane = float4(0.0, 0.0, 0.0, near * exp(float(cz + 1) * perSlice)) - wRow;
        planes[planeCount++] = plane / wLength;
    }

    uint wanted = 0;
    uint stored = 0;
    uint *indices = scene->clusterIndices + id.x * MAX_PER_CLUSTER;
    // pass 0: the lights that reach everywhere; pass 1: the others, by their sphere
    for (uint pass = 0; pass < 2; ++pass) {
        for (uint i = 0; i < pc.lightCount; ++i) {
            LightGpu *light = &pc.lights[i];
            const bool everywhere = light->info.x == LIGHT_DIRECTIONAL || light->positionRange.w <= 0.0;
            if (everywhere != (pass == 0)) {
                continue;
            }
            bool touches = true;
            if (!everywhere) {
                const float radius = light->positionRange.w + PADDING;
                for (uint p = 0; p < planeCount && touches; ++p) {
                    touches = planeDistance(planes[p], light->positionRange.xyz) >= -radius;
                }
            }
            if (touches) {
                if (stored < MAX_PER_CLUSTER) {
                    indices[stored++] = i;
                }
                ++wanted;
            }
        }
    }
    scene->clusterCounts[id.x] = stored;
    if (wanted > stored) {
        pc.stats[0].add(wanted - stored);
    }
    pc.stats[1].max(wanted);
    if (stored > 0) {
        pc.stats[2].add(1);
        pc.stats[3].add(stored);
    }

    const uint decalCount = scene->decalInfo.x;
    if (decalCount > 0) {
        uint decalsWanted = 0;
        uint decalsStored = 0;
        uint *decalList = scene->decalIndices + id.x * MAX_DECALS_PER_CLUSTER;
        for (uint d = 0; d < decalCount; ++d) {
            const float4 sphere = scene->decals[d].sphere;
            bool touches = true;
            for (uint p = 0; p < planeCount && touches; ++p) {
                touches = planeDistance(planes[p], sphere.xyz) >= -(sphere.w + PADDING);
            }
            if (touches) {
                if (decalsStored < MAX_DECALS_PER_CLUSTER) {
                    decalList[decalsStored++] = d;
                }
                ++decalsWanted;
            }
        }
        scene->decalCounts[id.x] = decalsStored;
        if (decalsWanted > decalsStored) {
            pc.stats[4].add(decalsWanted - decalsStored);
        }
        pc.stats[5].max(decalsWanted);
        if (decalsStored > 0) {
            pc.stats[6].add(1);
            pc.stats[7].add(decalsStored);
        }
    }
}
