// Image-based lighting precompute (Task 5.7, decision 036): compute shaders that fill the environment cube (procedural sky, uniform colour or an
// equirectangular HDRI), build its mip chain, integrate the diffuse irradiance and prefilter the GGX specular reflection, and bake the BRDF
// lookup table. Cube faces are written as layers of a 2D array view in the order +X -X +Y -Y +Z -Z; the texel (x, y) of a face looks along
// cubeDirection(face, st) with st = ((x + 0.5) / size * 2 - 1, (y + 0.5) / size * 2 - 1), the Vulkan cube map convention (y of the face points down).
//
//   irradiance map: E / pi, the cosine-weighted mean radiance over the hemisphere around the direction (so diffuse = albedo * texel)
//   specular map:   mip m holds roughness m / (mips - 1), the radiance seen through a GGX lobe with N = V = R (split-sum, Karis 2013)
//   BRDF LUT:       x = N.V, y = roughness; r = scale of F0, g = bias (same GGX and height-correlated Smith as lib/brdf.slang)

#include "lib/brdf.slang"
#include "lib/sky.slang"

struct IblPush {
    float4 params; // x: roughness (specular, brdf)
    float4 sun;    // xyz: unit direction to the sun
    float4 color;  // xyz: uniform colour
    uint4 ints;    // x: size of the target, y: source mip (downsample) or source lod (irradiance, specular), z: sample count, w: unused
};
[[vk::push_constant]] IblPush pc;

[[vk::binding(0, 0)]] [format("rgba16f")] RWTexture2DArray<float4> dst;
[[vk::binding(1, 0)]] TextureCube<float4> srcCube;
[[vk::binding(2, 0)]] SamplerState srcSampler;
[[vk::binding(3, 0)]] Texture2D<float4> srcEquirect;

float3 cubeDirection(uint face, float2 st) {
    switch (face) {
    case 0: return float3(1.0, -st.y, -st.x);
    case 1: return float3(-1.0, -st.y, st.x);
    case 2: return float3(st.x, 1.0, st.y);
    case 3: return float3(st.x, -1.0, -st.y);
    case 4: return float3(st.x, -st.y, 1.0);
    default: return float3(-st.x, -st.y, -1.0);
    }
}

float3 texelDirection(uint3 id) {
    const float2 st = (float2(id.xy) + 0.5) / float(pc.ints.x) * 2.0 - 1.0;
    return normalize(cubeDirection(id.z, st));
}

float radicalInverse(uint bits) {
    bits = (bits << 16u) | (bits >> 16u);
    bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
    bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
    bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
    bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
    return float(bits) * 2.3283064365386963e-10;
}

float2 hammersley(uint i, uint count) {
    return float2(float(i) / float(count), radicalInverse(i));
}

// A half vector around +Z distributed like the GGX normal distribution (alpha = roughness^2).
float3 importanceSampleGgx(float2 xi, float alpha) {
    const float phi = 2.0 * PI * xi.x;
    const float cosTheta = sqrt((1.0 - xi.y) / (1.0 + (alpha * alpha - 1.0) * xi.y));
    const float sinTheta = sqrt(max(1.0 - cosTheta * cosTheta, 0.0));
    return float3(sinTheta * cos(phi), sinTheta * sin(phi), cosTheta);
}

void tangentFrame(float3 n, out float3 t, out float3 b) {
    const float3 up = abs(n.y) < 0.999 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
    t = normalize(cross(up, n));
    b = cross(n, t);
}

// pc.ints.w: 0 = procedural sky, 1 = uniform colour, 2 = equirectangular HDRI
[shader("compute")]
[numthreads(8, 8, 1)]
void csEnvironment(uint3 id : SV_DispatchThreadID) {
    if (id.x >= pc.ints.x || id.y >= pc.ints.x) {
        return;
    }
    const float3 d = texelDirection(id);
    float3 radiance;
    if (pc.ints.w == 0u) {
        radiance = skyRadiance(d, pc.sun.xyz);
    } else if (pc.ints.w == 1u) {
        radiance = pc.color.xyz;
    } else {
        const float2 uv = float2(atan2(d.z, d.x) / (2.0 * PI) + 0.5, acos(clamp(d.y, -1.0, 1.0)) / PI);
        radiance = srcEquirect.SampleLevel(srcSampler, uv, 0).rgb;
    }
    dst[id] = float4(radiance, 1.0);
}

// mip (pc.ints.y + 1) of the environment from mip pc.ints.y: the bilinear tap at a texel's centre is the mean of its four source texels
[shader("compute")]
[numthreads(8, 8, 1)]
void csDownsample(uint3 id : SV_DispatchThreadID) {
    if (id.x >= pc.ints.x || id.y >= pc.ints.x) {
        return;
    }
    dst[id] = float4(srcCube.SampleLevel(srcSampler, texelDirection(id), 0).rgb, 1.0);
}

// E / pi: the cosine-weighted mean over the hemisphere around the texel's direction, a regular grid of directions weighted by cos * sin
// and normalised by the sum of the weights (a uniform environment gives exactly its own value)
[shader("compute")]
[numthreads(8, 8, 1)]
void csIrradiance(uint3 id : SV_DispatchThreadID) {
    if (id.x >= pc.ints.x || id.y >= pc.ints.x) {
        return;
    }
    const float3 n = texelDirection(id);
    float3 t, b;
    tangentFrame(n, t, b);
    const uint phiSteps = 64u;
    const uint thetaSteps = 32u;
    float3 sum = float3(0.0, 0.0, 0.0);
    float weights = 0.0;
    for (uint j = 0u; j < thetaSteps; ++j) {
        const float theta = (float(j) + 0.5) / float(thetaSteps) * 0.5 * PI;
        const float weight = cos(theta) * sin(theta);
        for (uint i = 0u; i < phiSteps; ++i) {
            const float phi = (float(i) + 0.5) / float(phiSteps) * 2.0 * PI;
            const float3 tangent = float3(sin(theta) * cos(phi), sin(theta) * sin(phi), cos(theta));
            const float3 l = t * tangent.x + b * tangent.y + n * tangent.z;
            sum += srcCube.SampleLevel(srcSampler, l, float(pc.ints.y)).rgb * weight;
            weights += weight;
        }
    }
    dst[id] = float4(sum / weights, 1.0);
}

// GGX importance sampling with N = V = R; the source lod of each sample follows its solid angle (filtered importance sampling, Krivanek 2007),
// so a sharp sun lobe does not leave fireflies
[shader("compute")]
[numthreads(8, 8, 1)]
void csSpecular(uint3 id : SV_DispatchThreadID) {
    if (id.x >= pc.ints.x || id.y >= pc.ints.x) {
        return;
    }
    const float3 n = texelDirection(id);
    const float roughness = pc.params.x;
    if (roughness <= 0.0) {
        dst[id] = float4(srcCube.SampleLevel(srcSampler, n, float(pc.ints.y)).rgb, 1.0);
        return;
    }
    float3 t, b;
    tangentFrame(n, t, b);
    const float alpha = max(roughness * roughness, MIN_ALPHA);
    uint srcWidth, srcHeight, srcLevels;
    srcCube.GetDimensions(0, srcWidth, srcHeight, srcLevels);
    const float texelSolidAngle = 4.0 * PI / (6.0 * float(srcWidth) * float(srcWidth));
    float3 sum = float3(0.0, 0.0, 0.0);
    float weights = 0.0;
    for (uint k = 0u; k < pc.ints.z; ++k) {
        const float3 h = importanceSampleGgx(hammersley(k, pc.ints.z), alpha);
        const float3 hWorld = t * h.x + b * h.y + n * h.z;
        const float3 l = 2.0 * dot(n, hWorld) * hWorld - n;
        const float nDotL = dot(n, l);
        if (nDotL > 0.0) {
            const float nDotH = saturate(h.z);
            const float pdf = distributionGgx(nDotH, alpha) * 0.25; // D * NdotH / (4 VdotH) with V = N
            const float sampleSolidAngle = 1.0 / (float(pc.ints.z) * pdf + 1e-4);
            const float lod = clamp(0.5 * log2(sampleSolidAngle / texelSolidAngle) + 1.0, 0.0, float(srcLevels - 1u));
            sum += srcCube.SampleLevel(srcSampler, l, lod).rgb * nDotL;
            weights += nDotL;
        }
    }
    dst[id] = float4(sum / max(weights, 1e-4), 1.0);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csBrdf(uint3 id : SV_DispatchThreadID) {
    if (id.x >= pc.ints.x || id.y >= pc.ints.x) {
        return;
    }
    const float nDotV = (float(id.x) + 0.5) / float(pc.ints.x);
    const float roughness = (float(id.y) + 0.5) / float(pc.ints.x);
    const float alpha = max(roughness * roughness, MIN_ALPHA);
    const float3 v = float3(sqrt(1.0 - nDotV * nDotV), 0.0, nDotV);
    float a = 0.0;
    float bias = 0.0;
    for (uint k = 0u; k < pc.ints.z; ++k) {
        const float3 h = importanceSampleGgx(hammersley(k, pc.ints.z), alpha);
        const float3 l = 2.0 * dot(v, h) * h - v;
        const float nDotL = saturate(l.z);
        const float nDotH = saturate(h.z);
        const float vDotH = saturate(dot(v, h));
        if (nDotL > 0.0 && nDotH > 0.0) {
            const float gVis = 4.0 * visibilitySmithGgx(nDotL, nDotV, alpha) * nDotL * vDotH / nDotH;
            const float fc = pow(1.0 - vDotH, 5.0);
            a += (1.0 - fc) * gVis;
            bias += fc * gVis;
        }
    }
    dst[uint3(id.xy, 0u)] = float4(a / float(pc.ints.z), bias / float(pc.ints.z), 0.0, 1.0);
}
