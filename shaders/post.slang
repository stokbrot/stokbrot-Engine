// The post chain (Task 5.8, decision 037): replaces the blit from the scene target. Compute: a luminance histogram of the scene target and the
// adapted auto exposure, then a bloom chain (13-tap downsample, tent upsample, every level blended with half of the one above, so the weights
// add up to 1 and the blurred image has the energy of its input). Graphics: one full-screen triangle that mixes the bloom in, applies the
// exposure and the tonemapper, and writes the sRGB 8-bit target (the attachment encodes to sRGB).
//
// Set 0 (one layout for every kernel; a kernel only uses the bindings it reads, the others are not written):
//   0 hdr scene target (sampled)           1 source of a bloom pass / the bloom for the tonemapper (sampled)
//   2 bloom destination level (storage)    3 linear clamp sampler
//   4 histogram (storage, r32ui, 256x1)    5 exposure (storage, r32f 1x1)    6 exposure (sampled)

struct PostPush {
    float4 params; // x: manual exposure (linear, 2^EV), y: bloom strength, z: seconds since the last frame (0 = jump), w: adaptation speed (1/s)
    uint4 ints;    // x: tonemapper, y: flags (1 bloom, 2 auto exposure), z: width of the scene target, w: height of the scene target
    uint4 more;    // x: width of the destination, y: height of the destination, z: 1 = the exposure image was never written, w: unused
    float4 grade;  // Task 13.2a: x: temperature, y: tint, z: contrast, w: saturation
    float4 lift;   // xyz: lift, w: LUT strength
    float4 gamma;  // xyz: gamma
    float4 gain;   // xyz: gain
};
[[vk::push_constant]] PostPush pc;

[[vk::binding(0, 0)]] Texture2D<float4> hdr;
[[vk::binding(1, 0)]] Texture2D<float4> source;
[[vk::binding(2, 0)]] [format("rgba16f")] RWTexture2D<float4> bloomDst;
[[vk::binding(3, 0)]] SamplerState linearSampler;
[[vk::binding(4, 0)]] [format("r32ui")] RWTexture2D<uint> histogram;
[[vk::binding(5, 0)]] [format("r32f")] RWTexture2D<float> exposureStore;
[[vk::binding(6, 0)]] Texture2D<float> exposureSampled;
[[vk::binding(7, 0)]] Texture2D<float4> gradingLut; // a 32^3 LUT as a 1024 x 32 strip (red inside a slice, blue picks the slice)

static const float HISTOGRAM_MIN_LOG2 = -8.0;
static const float HISTOGRAM_RANGE_LOG2 = 16.0;
static const float MIDDLE_GREY = 0.18;
static const float MIN_EXPOSURE = 1.0 / 256.0;
static const float MAX_EXPOSURE = 1024.0;
static const float MAX_RADIANCE = 65000.0; // one stray infinite pixel must not turn the whole bloom chain white

float luminance(float3 c) {
    return dot(c, float3(0.2126, 0.7152, 0.0722));
}

// ---- exposure: histogram of log2 luminance (bin 0: darker than the range, ignored by the average) and its adaptation ----

groupshared uint localBins[256];

[shader("compute")]
[numthreads(16, 16, 1)]
void csHistogram(uint3 id : SV_DispatchThreadID, uint index : SV_GroupIndex) {
    localBins[index] = 0u;
    GroupMemoryBarrierWithGroupSync();
    if (id.x < pc.ints.z && id.y < pc.ints.w) {
        const float lum = luminance(min(hdr.Load(int3(id.xy, 0)).rgb, MAX_RADIANCE));
        uint bin = 0u;
        if (lum > exp2(HISTOGRAM_MIN_LOG2)) { // false for NaN and negative values as well
            bin = uint(clamp((log2(lum) - HISTOGRAM_MIN_LOG2) / HISTOGRAM_RANGE_LOG2 * 254.0 + 1.0, 1.0, 255.0));
        }
        uint ignored;
        InterlockedAdd(localBins[bin], 1u, ignored);
    }
    GroupMemoryBarrierWithGroupSync();
    uint ignoredGlobal;
    InterlockedAdd(histogram[uint2(index, 0)], localBins[index], ignoredGlobal);
}

groupshared uint counts[256];

[shader("compute")]
[numthreads(256, 1, 1)]
void csExposure(uint index : SV_GroupIndex) {
    counts[index] = histogram[uint2(index, 0)];
    GroupMemoryBarrierWithGroupSync();
    if (index == 0u) {
        float weighted = 0.0;
        float total = 0.0;
        for (uint bin = 1u; bin < 256u; ++bin) {
            const float count = float(counts[bin]);
            weighted += count * (float(bin - 1u) + 0.5) / 254.0;
            total += count;
        }
        const float previous = pc.more.z != 0u ? 1.0 : exposureStore[uint2(0, 0)];
        float result = previous;
        if (total > 0.0) {
            const float averageLog2 = weighted / total * HISTOGRAM_RANGE_LOG2 + HISTOGRAM_MIN_LOG2;
            const float target = clamp(MIDDLE_GREY / exp2(averageLog2), MIN_EXPOSURE, MAX_EXPOSURE);
            const float blend = pc.params.z > 0.0 ? 1.0 - exp(-pc.params.z * pc.params.w) : 1.0;
            result = previous + (target - previous) * blend;
        }
        exposureStore[uint2(0, 0)] = result;
    }
    GroupMemoryBarrierWithGroupSync();
    histogram[uint2(index, 0)] = 0u; // empty for the next frame
}

// ---- bloom ----

float3 fetch(float2 uv) {
    return min(source.SampleLevel(linearSampler, uv, 0).rgb, MAX_RADIANCE);
}

// 13 taps (Jimenez, "Next generation post processing in Call of Duty: Advanced Warfare"); the weights add up to 1.
[shader("compute")]
[numthreads(8, 8, 1)]
void csBloomDown(uint3 id : SV_DispatchThreadID) {
    if (id.x >= pc.more.x || id.y >= pc.more.y) {
        return;
    }
    uint sourceWidth, sourceHeight;
    source.GetDimensions(sourceWidth, sourceHeight);
    const float2 texel = 1.0 / float2(sourceWidth, sourceHeight);
    const float2 uv = (float2(id.xy) + 0.5) / float2(pc.more.xy);
    const float3 a = fetch(uv + texel * float2(-2.0, 2.0));
    const float3 b = fetch(uv + texel * float2(0.0, 2.0));
    const float3 c = fetch(uv + texel * float2(2.0, 2.0));
    const float3 d = fetch(uv + texel * float2(-2.0, 0.0));
    const float3 e = fetch(uv);
    const float3 f = fetch(uv + texel * float2(2.0, 0.0));
    const float3 g = fetch(uv + texel * float2(-2.0, -2.0));
    const float3 h = fetch(uv + texel * float2(0.0, -2.0));
    const float3 i = fetch(uv + texel * float2(2.0, -2.0));
    const float3 j = fetch(uv + texel * float2(-1.0, 1.0));
    const float3 k = fetch(uv + texel * float2(1.0, 1.0));
    const float3 l = fetch(uv + texel * float2(-1.0, -1.0));
    const float3 m = fetch(uv + texel * float2(1.0, -1.0));
    const float3 result = e * 0.125 + (a + c + g + i) * 0.03125 + (b + d + f + h) * 0.0625 + (j + k + l + m) * 0.125;
    bloomDst[id.xy] = float4(result, 1.0);
}

// The level above (smaller, already finished) through a 3x3 tent, mixed half and half into this level.
[shader("compute")]
[numthreads(8, 8, 1)]
void csBloomUp(uint3 id : SV_DispatchThreadID) {
    if (id.x >= pc.more.x || id.y >= pc.more.y) {
        return;
    }
    uint sourceWidth, sourceHeight;
    source.GetDimensions(sourceWidth, sourceHeight);
    const float2 texel = 1.0 / float2(sourceWidth, sourceHeight);
    const float2 uv = (float2(id.xy) + 0.5) / float2(pc.more.xy);
    float3 tent = fetch(uv) * 4.0;
    tent += (fetch(uv + texel * float2(-1.0, 0.0)) + fetch(uv + texel * float2(1.0, 0.0)) + fetch(uv + texel * float2(0.0, -1.0)) +
             fetch(uv + texel * float2(0.0, 1.0))) * 2.0;
    tent += fetch(uv + texel * float2(-1.0, -1.0)) + fetch(uv + texel * float2(1.0, -1.0)) + fetch(uv + texel * float2(-1.0, 1.0)) +
            fetch(uv + texel * float2(1.0, 1.0));
    tent *= 1.0 / 16.0;
    bloomDst[id.xy] = float4(lerp(bloomDst[id.xy].rgb, tent, 0.5), 1.0);
}

// ---- tonemappers: 0 none (clamp), 1 Reinhard, 2 ACES (Narkowicz fit), 3 Khronos PBR Neutral ----

float3 tonemapNeutral(float3 color) {
    const float startCompression = 0.8 - 0.04;
    const float desaturation = 0.15;
    const float x = min(color.r, min(color.g, color.b));
    const float offset = x < 0.08 ? x - 6.25 * x * x : 0.04;
    color -= offset;
    const float peak = max(color.r, max(color.g, color.b));
    if (peak < startCompression) {
        return color;
    }
    const float d = 1.0 - startCompression;
    const float newPeak = 1.0 - d * d / (peak + d - startCompression);
    color *= newPeak / peak;
    const float g = 1.0 - 1.0 / (desaturation * (peak - newPeak) + 1.0);
    return lerp(color, newPeak * float3(1.0, 1.0, 1.0), g);
}

float3 tonemap(float3 color, uint mode) {
    color = max(color, 0.0);
    switch (mode) {
    case 1u: return color / (1.0 + color);
    case 2u: return saturate((color * (2.51 * color + 0.03)) / (color * (2.43 * color + 0.59) + 0.14));
    case 3u: return saturate(tonemapNeutral(color));
    default: return saturate(color);
    }
}

struct PostVsOut {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

[shader("vertex")]
PostVsOut vsPost(uint vertexId : SV_VertexID) {
    const float2 uv = float2(float((vertexId << 1) & 2), float(vertexId & 2));
    PostVsOut output;
    output.uv = uv;
    output.position = float4(uv * 2.0 - 1.0, 0.0, 1.0);
    return output;
}

float3 srgbEncode(float3 c) {
    return select(c <= 0.0031308, c * 12.92, 1.055 * pow(max(c, 0.0), 1.0 / 2.4) - 0.055);
}
float3 srgbDecode(float3 c) {
    return select(c <= 0.04045, c / 12.92, pow((max(c, 0.0) + 0.055) / 1.055, 2.4));
}

float3 sampleGradingLut(float3 c) {
    c = saturate(c);
    float b = c.b * 31.0;
    float s0 = floor(b);
    float s1 = min(s0 + 1.0, 31.0);
    float f = b - s0;
    float v = (c.g * 31.0 + 0.5) / 32.0;
    float u0 = (s0 * 32.0 + c.r * 31.0 + 0.5) / 1024.0;
    float u1 = (s1 * 32.0 + c.r * 31.0 + 0.5) / 1024.0;
    return lerp(gradingLut.SampleLevel(linearSampler, float2(u0, v), 0).rgb, gradingLut.SampleLevel(linearSampler, float2(u1, v), 0).rgb, f);
}

// Mirrors gradeColor() in engine/src/render/color_grading.cpp
float3 colorGrade(float3 c) {
    c *= float3(1.0 + 0.3 * pc.grade.x, 1.0 - 0.3 * pc.grade.y, 1.0 - 0.3 * pc.grade.x);
    c = c * pc.gain.xyz;
    c = c + pc.lift.xyz * (1.0 - c);
    c = pow(max(c, 0.0), 1.0 / max(pc.gamma.xyz, 0.01));
    c = 0.18 * pow(max(c, 0.0) / 0.18, max(pc.grade.z, 0.01));
    float luma = luminance(c);
    c = saturate(lerp(float3(luma, luma, luma), c, pc.grade.w));
    if ((pc.ints.y & 8u) != 0u) {
        float3 encoded = srgbEncode(c);
        c = srgbDecode(lerp(encoded, sampleGradingLut(encoded), pc.lift.w));
    }
    return c;
}

[shader("fragment")]
float4 fsPost(PostVsOut input) : SV_Target {
    float3 color = hdr.Load(int3(int2(input.position.xy), 0)).rgb;
    if ((pc.ints.y & 1u) != 0u) {
        color = lerp(color, source.SampleLevel(linearSampler, input.uv, 0).rgb, pc.params.y);
    }
    float exposure = pc.params.x;
    if ((pc.ints.y & 2u) != 0u) {
        exposure *= exposureSampled.Load(int3(0, 0, 0));
    }
    float3 mapped = tonemap(color * exposure, pc.ints.x);
    if ((pc.ints.y & 4u) != 0u) {
        mapped = colorGrade(mapped);
    }
    return float4(mapped, 1.0);
}
