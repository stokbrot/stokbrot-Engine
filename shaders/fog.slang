// Volumetric fog (Task 11.10, decision 106): two compute passes over a froxel volume of 160 x 90 x 64 voxels in the camera's view (a 2D array image, one
// layer per depth slice). The slices are exponential in view depth between SceneGpu::fogRange x and y, the texels cover the screen in NDC.
//   csScatter   one thread per voxel: the extinction (height fog and the fog volumes) and the light scattered towards the camera there (the sun with the
//               cascaded shadow maps, the lights listed in the clusters without shadows, the ambient light), times the exposure; the depth of the sample is
//               jittered per frame inside the voxel, and the result is blended with last frame's, reprojected and clamped to the range around the new value.
//   csIntegrate one thread per column: front to back over the 64 slices, in-scattering and transmittance up to the far edge of every slice
//               (analytic integral over the slice for constant extinction and scattering).
// The lit shader and the sky read the integrated volume (lib/fog_volume.slang). No density gives extinction 0 everywhere: T = 1 and no light added,
// exactly.

#include "lib/gpu_records.slang"

struct FogPush {
    SceneGpu *scene;
    LightGpu *lights;
    float jitter;        // offset of this frame's samples inside a voxel, in slices (-0.5 .. 0.5)
    float historyWeight; // 0 = no usable history
    uint lightCount;
    uint pad0;
};
[[vk::push_constant]] FogPush pc;

[[vk::binding(0, 0)]] Texture2DArray<float> shadowMap;
[[vk::binding(1, 0)]] SamplerComparisonState shadowSampler;
[[vk::binding(2, 0)]] TextureCube<float4> irradianceMap;
[[vk::binding(3, 0)]] SamplerState linearSampler;
[[vk::binding(4, 0)]] Texture2DArray<float4> history;
[[vk::binding(5, 0)]] RWTexture2DArray<float4> scatterOut;
[[vk::binding(6, 0)]] RWTexture2DArray<float4> integratedOut;
[[vk::binding(7, 0)]] Texture2DArray<float4> scatterIn;

static const uint WIDTH = 160;
static const uint HEIGHT = 90;
static const uint DEPTH = 64;
static const float PI = 3.14159265358979;

float rangeWindow(float distanceSquared, float range) {
    if (range <= 0.0) {
        return 1.0;
    }
    const float ratio = distanceSquared / (range * range);
    const float window = saturate(1.0 - ratio * ratio);
    return window * window;
}

// the cluster of the lit shader (pbr.slang clusterOf)
uint clusterOf(SceneGpu *scene, float3 worldPosition) {
    const float4 clip = mul(scene->viewProjNoJitter, float4(worldPosition, 1.0));
    const float w = max(clip.w, 1e-6);
    const int tilesX = int(scene->clusterGrid.x);
    const int tilesY = int(scene->clusterGrid.y);
    const int slices = int(scene->clusterGrid.z);
    const int tx = clamp(int(floor((clip.x / w * 0.5 + 0.5) * float(tilesX))), 0, tilesX - 1);
    const int ty = clamp(int(floor((clip.y / w * 0.5 + 0.5) * float(tilesY))), 0, tilesY - 1);
    const int slice = clamp(int(floor(log(max(w / scene->clusterParams.x, 1.0)) * scene->clusterParams.z)), 0, slices - 1);
    return uint((slice * tilesY + ty) * tilesX + tx);
}

// 1 = lit, 0 = in the sun's shadow: one hardware comparison (2x2 bilinear) in the cascade the camera depth picks, no normal offset
float sunShadow(SceneGpu *scene, float3 worldPosition) {
    const float viewDepth = dot(worldPosition - scene->cameraExposure.xyz, scene->cameraForward.xyz);
    if (scene->cameraForward.w <= 0.0 || viewDepth >= scene->cameraForward.w) {
        return 1.0;
    }
    uint cascade = 0;
    for (uint i = 0; i < 3; ++i) {
        if (viewDepth > scene->cascadeSplits[i]) {
            cascade = i + 1;
        }
    }
    const float4 clip = mul(scene->cascadeViewProj[cascade], float4(worldPosition, 1.0));
    const float2 uv = clip.xy * 0.5 + 0.5;
    const float reference = clip.z - (scene->shadowParams.y + 2.0 * scene->cascadeTexel[cascade]) / scene->cascadeDepthRange[cascade];
    return shadowMap.SampleCmpLevelZero(shadowSampler, float3(uv, float(cascade)), reference);
}

// Henyey-Greenstein, normalised over the sphere; cosTheta between the direction the light travels and the direction towards the camera
float hgPhase(float cosTheta, float g) {
    const float g2 = g * g;
    return (1.0 - g2) / (4.0 * PI * pow(max(1.0 + g2 - 2.0 * g * cosTheta, 1e-4), 1.5));
}

// the world position at view depth `depth` on the ray through the NDC position `ndc`; `perDepth` is the length of the ray per metre of view depth
float3 voxelPosition(SceneGpu *scene, float2 ndc, float depth, out float perDepth) {
    const float4 h = mul(scene->fogInverse, float4(ndc, 0.5, 1.0));
    const float3 p = h.xyz / h.w;
    const float3 camera = scene->cameraExposure.xyz;
    const float wP = max(mul(scene->viewProjNoJitter, float4(p, 1.0)).w, 1e-6);
    perDepth = length(p - camera) / wP;
    return camera + (p - camera) * (depth / wP);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csScatter(uint3 id : SV_DispatchThreadID) {
    if (id.x >= WIDTH || id.y >= HEIGHT || id.z >= DEPTH) {
        return;
    }
    SceneGpu *scene = pc.scene;
    const float2 uv = (float2(id.xy) + 0.5) / float2(float(WIDTH), float(HEIGHT));
    const float2 ndc = uv * 2.0 - 1.0;
    const float near = scene->fogRange.x;
    const float perSlice = scene->fogRange.w;
    const float s = float(id.z) + 0.5 + pc.jitter;
    const float depth = near * exp(s * perSlice);
    float perDepth;
    const float3 world = voxelPosition(scene, ndc, depth, perDepth);

    // the fog here: the global height fog plus the boxes; the colour is the extinction-weighted mean of the albedos
    float extinction = scene->fogParams.x * exp(-scene->fogParams.z * max(world.y - scene->fogParams.y, 0.0));
    float3 albedoSum = scene->fogColor.xyz * extinction;
    for (uint k = 0; k < scene->fogInfo.y; ++k) {
        FogVolumeGpu *volume = &scene->fogVolumes[k];
        const float3 local = mul(volume->worldToBox, float4(world, 1.0)).xyz;
        const float3 edge = (0.5 - abs(local)) * volume->sizeBlend.xyz; // metres to the nearest face on each axis (negative outside)
        const float nearest = min(edge.x, min(edge.y, edge.z));
        if (nearest <= 0.0) {
            continue;
        }
        const float weight = saturate(nearest / max(volume->sizeBlend.w, 1e-4));
        const float sigma = volume->colorDensity.a * weight;
        extinction += sigma;
        albedoSum += volume->colorDensity.rgb * sigma;
    }
    float4 current = float4(0.0, 0.0, 0.0, 0.0);
    if (extinction > 0.0) {
        const float3 albedo = albedoSum / extinction;
        const float3 toCamera = normalize(scene->cameraExposure.xyz - world);
        const float g = clamp(scene->fogParams.w, -0.95, 0.95);
        float3 light = float3(0.0, 0.0, 0.0);
        // the lights listed in this position's cluster (directional ones first); only the sun has a shadow here
        const uint cluster = clusterOf(scene, world);
        const uint count = scene->clusterCounts[cluster];
        uint *list = scene->clusterIndices + cluster * uint(scene->clusterParams.w);
        for (uint j = 0; j < count; ++j) {
            LightGpu *lamp = &pc.lights[list[j]];
            float3 toLight;
            float attenuation = 1.0;
            if (lamp->info.x == LIGHT_DIRECTIONAL) {
                toLight = -normalize(lamp->direction.xyz);
                if (lamp->info.y == 1) {
                    attenuation = sunShadow(scene, world);
                }
            } else {
                const float3 delta = lamp->positionRange.xyz - world;
                const float distanceSquared = max(dot(delta, delta), 1e-8);
                toLight = delta * rsqrt(distanceSquared);
                attenuation = rangeWindow(distanceSquared, lamp->positionRange.w) / distanceSquared;
                if (lamp->info.x == LIGHT_SPOT) {
                    const float cone = saturate(dot(normalize(lamp->direction.xyz), -toLight) * lamp->spot.x + lamp->spot.y);
                    attenuation *= cone * cone;
                }
            }
            if (attenuation > 0.0) {
                light += lamp->radiance.xyz * (attenuation * hgPhase(dot(-toLight, toCamera), g));
            }
        }
        // the ambient light: the mean radiance from all around (the irradiance map holds E / pi: up and down averaged), or the constant ambient
        float3 ambient = scene->ambient.xyz;
        if (scene->iblParams.y >= 0.5) {
            ambient = 0.5 * (irradianceMap.SampleLevel(linearSampler, float3(0.0, 1.0, 0.0), 0).rgb + irradianceMap.SampleLevel(linearSampler, float3(0.0, -1.0, 0.0), 0).rgb) * scene->iblParams.x;
        }
        light += ambient;
        current = float4(light * albedo * (extinction * scene->cameraExposure.w), extinction);
    }

    // last frame's value at this world position: reprojected, clamped to the range around the new value (a changed fog still arrives in a few frames)
    float4 result = current;
    if (pc.historyWeight > 0.0) {
        const float4 previous = mul(scene->previousViewProj, float4(world, 1.0));
        if (previous.w > 1e-4) {
            const float2 previousUv = previous.xy / previous.w * 0.5 + 0.5;
            const float previousS = log(max(previous.w / near, 1e-6)) / perSlice; // boundary coordinate; voxel k's centre is k + 0.5
            if (all(previousUv > 0.0) && all(previousUv < 1.0) && previousS > 0.0 && previousS < float(DEPTH)) {
                const float layer = clamp(previousS - 0.5, 0.0, float(DEPTH - 1));
                const float lower = floor(layer);
                const float t = layer - lower;
                const float4 h0 = history.SampleLevel(linearSampler, float3(previousUv, lower), 0);
                const float4 h1 = history.SampleLevel(linearSampler, float3(previousUv, min(lower + 1.0, float(DEPTH - 1))), 0);
                const float4 clamped = clamp(lerp(h0, h1, t), current * 0.5, current * 1.5);
                result = lerp(current, clamped, pc.historyWeight);
            }
        }
    }
    scatterOut[id] = result;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csIntegrate(uint3 id : SV_DispatchThreadID) {
    if (id.x >= WIDTH || id.y >= HEIGHT) {
        return;
    }
    SceneGpu *scene = pc.scene;
    const float2 ndc = (float2(id.xy) + 0.5) / float2(float(WIDTH), float(HEIGHT)) * 2.0 - 1.0;
    const float near = scene->fogRange.x;
    const float perSlice = scene->fogRange.w;
    float perDepth;
    voxelPosition(scene, ndc, near, perDepth);
    float3 inScattered = float3(0.0, 0.0, 0.0);
    float transmittance = 1.0;
    float boundary = near; // view depth of the slice's near edge
    for (uint z = 0; z < DEPTH; ++z) {
        const float nextBoundary = near * exp(float(z + 1) * perSlice);
        const float length = (nextBoundary - boundary) * perDepth;
        boundary = nextBoundary;
        const float4 voxel = scatterIn.Load(int4(int3(id.xy, z), 0));
        const float sliceT = exp(-voxel.a * length);
        // the light scattered along the slice, attenuated inside it: integral of S * exp(-ext * x) dx for the voxel's constant extinction and scattering S
        float3 gained = voxel.rgb * length;
        if (voxel.a > 1e-6) {
            gained = voxel.rgb * ((1.0 - sliceT) / voxel.a);
        }
        inScattered += transmittance * gained;
        transmittance *= sliceT;
        integratedOut[int3(id.xy, z)] = float4(inScattered, transmittance);
    }
}
