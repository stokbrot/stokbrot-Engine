// The lightmap baker's path tracer (Task 11.9b, decision 104): one thread per atlas texel. The CPU has written the world position and normal of
// every texel (a texel no triangle covers has w = 0 and is skipped); this shader estimates V = E / pi there, the cosine-weighted mean of the incoming
// radiance, which the lit shader later multiplies by the albedo (Lambert: albedo / pi * E). Each sample is
//   direct(p, n) + a path of up to `bounces` cosine-sampled surface hits: sky on a miss, emissive and direct light at every hit, throughput *= albedo.
// Direct light is every scene light with a shadow ray (same units and falloff as pbr.slang: lux for a directional light, candela for the others,
// rangeWindow and the spot cone squared). The geometry is opaque (one acceleration structure, one instance); a hit finds its triangle by the primitive
// index. The random numbers come from a counter-based generator keyed by (seed, texel, sample), so a run is repeatable bit for bit on one device.
// The result is added into `accum` (two float4 per texel; [0].xyz: the radiance sum over the samples of this dispatch, [0].w: the number of rays traced,
// [1].xyz: the sum of the direct light at the texel alone, which has no noise: shadow rays to point, spot and directional lights are exact, so the CPU
// denoises only the rest (decision 107)), so a bake can be cut into several short dispatches.

#include "lib/brdf.slang"
#include "lib/sky.slang"

struct BakeMaterial {
    float4 baseColor;     // linear; a texture multiplies it
    float4 emissiveTex;   // xyz: emissive radiance, w: index of the base colour texture (-1 = none)
};

struct BakeLight {
    float4 positionRange; // xyz: position (point, spot), w: range (0 = none)
    float4 direction;     // xyz: the way the light travels (directional, spot)
    float4 radiance;      // xyz: colour * intensity
    float4 spot;          // x: angle scale, y: angle offset, z: kind (0 directional, 1 point, 2 spot)
};

struct BakeParams {
    float4 *texelPos;
    float4 *texelNormal;
    float4 *accum;
    float *positions;     // world space, 3 floats per vertex (the acceleration structure's vertices)
    float2 *uv0;          // per vertex
    uint *indices;        // 3 per triangle
    uint *triMaterial;    // per triangle
    BakeMaterial *materials;
    BakeLight *lights;
    uint texelCount;
    uint lightCount;
    uint bounces;
    uint seed;
    uint pad0;
    uint pad1;
    float4 sunSky;        // xyz: direction to the sun, w: sky mode (0 black, 1 constant colour, 2 procedural sky)
    float4 skyColor;      // xyz: constant colour (mode 1) or 1 (mode 2), times the environment intensity
};

struct BakePush {
    BakeParams *params;
    uint sampleOffset;
    uint sampleCount;
};
[[vk::push_constant]] BakePush pc;

[[vk::binding(0, 0)]] RaytracingAccelerationStructure tlas;
[[vk::binding(1, 0)]] SamplerState linearSampler;
[[vk::binding(2, 0)]] Texture2D<float4> textures[32];

static const float RAY_BIAS = 0.002;
static const float FAR = 1.0e6;

uint pcgHash(uint v) {
    const uint state = v * 747796405u + 2891336453u;
    const uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

float nextRandom(inout uint state) {
    state = pcgHash(state);
    return float(state >> 8u) * (1.0 / 16777216.0);
}

float3 cosineSample(float3 n, float u1, float u2) {
    const float r = sqrt(u1);
    const float phi = 2.0 * PI * u2;
    const float3 local = float3(r * cos(phi), r * sin(phi), sqrt(max(0.0, 1.0 - u1)));
    const float sgn = n.z >= 0.0 ? 1.0 : -1.0; // Duff et al., an orthonormal basis without a branch on the axis
    const float a = -1.0 / (sgn + n.z);
    const float b = n.x * n.y * a;
    const float3 t = float3(1.0 + sgn * n.x * n.x * a, sgn * b, -sgn * n.x);
    const float3 s = float3(b, sgn + n.y * n.y * a, -n.y);
    return normalize(local.x * t + local.y * s + local.z * n);
}

// true when something blocks the ray
bool occluded(float3 origin, float3 direction, float tMax) {
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = direction;
    ray.TMin = 0.0;
    ray.TMax = tMax;
    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
    query.TraceRayInline(tlas, RAY_FLAG_NONE, 0xFF, ray);
    query.Proceed();
    return query.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
}

// V = E / pi from the lights at a point: radiance * falloff * cos / pi, with a shadow ray each
float3 directLight(BakeParams *params, float3 p, float3 n, inout uint rays) {
    float3 sum = float3(0.0, 0.0, 0.0);
    const float3 origin = p + n * RAY_BIAS;
    for (uint i = 0; i < params->lightCount; ++i) {
        BakeLight *light = &params->lights[i];
        const uint kind = uint(light->spot.z);
        float3 l;
        float attenuation = 1.0;
        float distanceToLight = FAR;
        if (kind == 0u) {
            l = -normalize(light->direction.xyz);
        } else {
            const float3 toLight = light->positionRange.xyz - p;
            const float distanceSquared = max(dot(toLight, toLight), 1e-8);
            l = toLight * rsqrt(distanceSquared);
            distanceToLight = sqrt(distanceSquared);
            attenuation = rangeWindow(distanceSquared, light->positionRange.w) / distanceSquared;
            if (kind == 2u) {
                const float cone = saturate(dot(normalize(light->direction.xyz), -l) * light->spot.x + light->spot.y);
                attenuation *= cone * cone;
            }
        }
        const float nDotL = dot(n, l);
        if (nDotL <= 0.0 || attenuation <= 0.0) {
            continue;
        }
        rays += 1u;
        if (occluded(origin, l, max(distanceToLight - RAY_BIAS, 0.0))) {
            continue;
        }
        sum += light->radiance.xyz * (attenuation * nDotL / PI);
    }
    return sum;
}

float3 skyAt(BakeParams *params, float3 d) {
    const uint mode = uint(params->sunSky.w);
    if (mode == 0u) {
        return float3(0.0, 0.0, 0.0);
    }
    if (mode == 1u) {
        return params->skyColor.xyz;
    }
    return skyRadiance(d, params->sunSky.xyz) * params->skyColor.xyz;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void csBake(uint3 id : SV_DispatchThreadID) {
    BakeParams *params = pc.params;
    const uint texel = id.x;
    if (texel >= params->texelCount) {
        return;
    }
    const float4 posValid = params->texelPos[texel];
    if (posValid.w < 0.5) {
        return;
    }
    const float3 p = posValid.xyz;
    const float3 n = normalize(params->texelNormal[texel].xyz);
    float3 total = float3(0.0, 0.0, 0.0);
    float3 directTotal = float3(0.0, 0.0, 0.0);
    uint rays = 0u;
    for (uint s = 0; s < pc.sampleCount; ++s) {
        uint rng = pcgHash(texel ^ pcgHash((pc.sampleOffset + s) + pcgHash(params->seed)));
        const float3 direct = directLight(params, p, n, rays);
        directTotal += direct;
        float3 radiance = direct;
        float3 origin = p;
        float3 normal = n;
        float3 throughput = float3(1.0, 1.0, 1.0);
        for (uint bounce = 0; bounce < params->bounces; ++bounce) {
            const float u1 = nextRandom(rng);
            const float u2 = nextRandom(rng);
            const float3 direction = cosineSample(normal, u1, u2);
            RayDesc ray;
            ray.Origin = origin + normal * RAY_BIAS;
            ray.Direction = direction;
            ray.TMin = 0.0;
            ray.TMax = FAR;
            RayQuery<RAY_FLAG_FORCE_OPAQUE> query;
            query.TraceRayInline(tlas, RAY_FLAG_NONE, 0xFF, ray);
            query.Proceed();
            rays += 1u;
            if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT) {
                radiance += throughput * skyAt(params, direction);
                break;
            }
            const uint tri = query.CommittedPrimitiveIndex();
            const uint i0 = params->indices[3u * tri + 0u];
            const uint i1 = params->indices[3u * tri + 1u];
            const uint i2 = params->indices[3u * tri + 2u];
            const float3 p0 = float3(params->positions[3u * i0], params->positions[3u * i0 + 1u], params->positions[3u * i0 + 2u]);
            const float3 p1 = float3(params->positions[3u * i1], params->positions[3u * i1 + 1u], params->positions[3u * i1 + 2u]);
            const float3 p2 = float3(params->positions[3u * i2], params->positions[3u * i2 + 1u], params->positions[3u * i2 + 2u]);
            const float2 bary = query.CommittedTriangleBarycentrics();
            const float3 weights = float3(1.0 - bary.x - bary.y, bary.x, bary.y);
            const float hitT = query.CommittedRayT();
            const float3 hitPoint = ray.Origin + direction * hitT;
            float3 hitNormal = normalize(cross(p1 - p0, p2 - p0));
            if (dot(hitNormal, direction) > 0.0) {
                hitNormal = -hitNormal; // the surface is hit from its other side: shade the side that faces the ray
            }
            BakeMaterial *material = &params->materials[params->triMaterial[tri]];
            float3 albedo = material->baseColor.xyz;
            const int textureIndex = int(material->emissiveTex.w);
            if (textureIndex >= 0) {
                const float2 uv = params->uv0[i0] * weights.x + params->uv0[i1] * weights.y + params->uv0[i2] * weights.z;
                albedo *= textures[NonUniformResourceIndex(textureIndex)].SampleLevel(linearSampler, uv, 2.0).xyz;
            }
            radiance += throughput * material->emissiveTex.xyz;
            throughput *= albedo;
            radiance += throughput * directLight(params, hitPoint, hitNormal, rays);
            origin = hitPoint;
            normal = hitNormal;
        }
        total += radiance;
    }
    const float4 old = params->accum[2u * texel];
    params->accum[2u * texel] = float4(old.xyz + total, old.w + float(rays));
    params->accum[2u * texel + 1u] = float4(params->accum[2u * texel + 1u].xyz + directTotal, 0.0);
}
