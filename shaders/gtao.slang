// Ground-truth ambient occlusion (Task 11.7, decision 098), after Jimenez et al. 2016 ("Practical Real-Time Strategies for Accurate Indirect
// Occlusion") with the structure of Intel's XeGTAO. Three compute passes over the depth buffer of the pre-pass:
//   csGtao      half resolution: the normal comes from the depth (the nearer neighbour on each axis), two slice directions per pixel (rotated by a
//               per-pixel noise and the TAA jitter index), 8 steps to each side; the horizons of the slice give the visible arc, integrated with the
//               cosine weight. Positions are rebuilt with the inverse of the JITTERED view-projection, the matrix the depth was drawn with.
//   csDenoise   half resolution: 5x5 bilateral blur, the weight of a neighbour falls with the difference of the linear depths.
//   csUpsample  full resolution: the four nearest half resolution texels, bilinear times a depth weight (a texel stands for the full resolution
//               pixel at its top left corner), so the occlusion does not bleed over silhouettes.
// Result: R16F, 1 = open, 0 = closed; the sky (depth 0) is 1. The lit shader (pbr.slang) reads it at its own pixel.

struct GtaoPush {
    column_major float4x4 invViewProj; // jittered clip -> world
    float4 cameraRadius;               // xyz: camera position, w: radius in metres
    float focal;                       // full resolution pixels per unit of tan(angle) from the centre: a length r at view depth t covers r * focal / t pixels
    float power;                       // exponent of the result (render.gtao.intensity)
    float noise;                       // 0..1, moves the sampling pattern from frame to frame (the TAA jitter index)
    float falloffMul;
    float falloffAdd;                  // weight of a sample = saturate(distance * falloffMul + falloffAdd)
    float alpha;                       // linear depth t = beta / (depth - alpha) (reversed-Z perspective)
    float beta;
    float pad0;
    uint fullWidth;
    uint fullHeight;
    uint halfWidth;
    uint halfHeight;
};
[[vk::push_constant]] GtaoPush pc;

[[vk::binding(0, 0)]] Texture2D<float> depth;
[[vk::binding(1, 0)]] [format("r16f")] RWTexture2D<float> raw;     // half resolution, written by csGtao, read by csDenoise
[[vk::binding(2, 0)]] [format("r16f")] RWTexture2D<float> blurred; // half resolution, written by csDenoise, read by csUpsample
[[vk::binding(3, 0)]] [format("r16f")] RWTexture2D<float> result;  // full resolution, written by csUpsample

static const float PI = 3.14159265359;
static const float HALF_PI = 1.57079632679;
static const int SLICES = 2;
static const int STEPS = 8;
static const float MAX_PIXEL_RADIUS = 96.0;
static const float ANGLE_BIAS = 0.12; // radians

float3 worldPosition(int2 pixel, float d) {
    const float2 ndc = (float2(pixel) + 0.5) / float2(pc.fullWidth, pc.fullHeight) * 2.0 - 1.0;
    const float4 h = mul(pc.invViewProj, float4(ndc, d, 1.0));
    return h.xyz / h.w;
}

float linearDepth(float d) {
    return pc.beta / max(d - pc.alpha, 1e-9);
}

float interleavedNoise(float2 pixel) {
    return frac(52.9829189 * frac(dot(pixel, float2(0.06711056, 0.00583715))));
}

float fastAcos(float x) { // max error about 7e-5 (Lagarde): good enough for the horizon angles
    const float a = abs(x);
    float r = -0.0187293 * a + 0.0742610;
    r = r * a - 0.2121144;
    r = r * a + 1.5707288;
    r *= sqrt(max(1.0 - a, 0.0));
    return x >= 0.0 ? r : PI - r;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csGtao(uint3 id : SV_DispatchThreadID) {
    if (id.x >= pc.halfWidth || id.y >= pc.halfHeight) {
        return;
    }
    const int2 full = int2(id.xy) * 2;
    const int2 maxPixel = int2(pc.fullWidth, pc.fullHeight) - 1;
    const float d = depth.Load(int3(min(full, maxPixel), 0));
    if (d <= 0.0) {
        raw[id.xy] = 1.0; // the sky
        return;
    }
    const int2 center = min(full, maxPixel);
    const float3 p = worldPosition(center, d);
    const float3 v = normalize(pc.cameraRadius.xyz - p);

    // normal from the depth: on each axis the neighbour whose position is nearer to the pixel's plane
    const float dl = depth.Load(int3(max(center + int2(-1, 0), 0), 0));
    const float dr = depth.Load(int3(min(center + int2(1, 0), maxPixel), 0));
    const float dtop = depth.Load(int3(max(center + int2(0, -1), 0), 0));
    const float dbottom = depth.Load(int3(min(center + int2(0, 1), maxPixel), 0));
    const float tc = linearDepth(d);
    const float3 pl = worldPosition(max(center + int2(-1, 0), 0), dl > 0.0 ? dl : d);
    const float3 pr = worldPosition(min(center + int2(1, 0), maxPixel), dr > 0.0 ? dr : d);
    const float3 pt = worldPosition(max(center + int2(0, -1), 0), dtop > 0.0 ? dtop : d);
    const float3 pb = worldPosition(min(center + int2(0, 1), maxPixel), dbottom > 0.0 ? dbottom : d);
    const float3 ddx = abs(linearDepth(max(dl, 1e-6)) - tc) < abs(linearDepth(max(dr, 1e-6)) - tc) ? (p - pl) : (pr - p);
    const float3 ddy = abs(linearDepth(max(dtop, 1e-6)) - tc) < abs(linearDepth(max(dbottom, 1e-6)) - tc) ? (p - pt) : (pb - p);
    float3 n = normalize(cross(ddx, ddy));
    if (!all(isfinite(n))) {
        raw[id.xy] = 1.0;
        return;
    }
    if (dot(n, v) < 0.0) {
        n = -n;
    }

    const float radius = pc.cameraRadius.w;
    const float pixelRadius = min(radius * pc.focal / tc, MAX_PIXEL_RADIUS); // full resolution pixels
    if (pixelRadius < 2.0) {
        raw[id.xy] = 1.0;
        return;
    }
    const float noiseSlice = interleavedNoise(float2(id.xy));
    const float noiseStep = frac(interleavedNoise(float2(id.xy) + 17.0) + pc.noise * 0.6180339887);
    const float noiseRotation = frac(noiseSlice + pc.noise * 0.7548776662);

    float visibility = 0.0;
    for (int slice = 0; slice < SLICES; ++slice) {
        const float phi = (float(slice) + noiseRotation) * (PI / float(SLICES));
        const float2 omega = float2(cos(phi), sin(phi)); // in pixels, y grows downwards
        // the 3D direction of +omega: where the pixel one step along it sits at the same depth
        const float3 along = worldPosition(center + int2(round(omega * 4.0)), d) - p;
        const float3 directionVec = normalize(along);
        const float3 orthoDirection = directionVec - v * dot(directionVec, v);
        const float3 axisVec = normalize(cross(orthoDirection, v));
        const float3 projectedNormal = n - axisVec * dot(n, axisVec);
        const float projectedLength = length(projectedNormal);
        const float signNorm = sign(dot(orthoDirection, projectedNormal));
        const float cosNorm = saturate(dot(projectedNormal, v) / max(projectedLength, 1e-5));
        const float angleN = signNorm * fastAcos(cosNorm);

        const float lowHorizonCos0 = cos(angleN + HALF_PI);
        const float lowHorizonCos1 = cos(angleN - HALF_PI);
        float horizonCos0 = lowHorizonCos0;
        float horizonCos1 = lowHorizonCos1;
        for (int step = 0; step < STEPS; ++step) {
            const float s = (float(step) + noiseStep) / float(STEPS);
            const float distancePixels = max(s * s * pixelRadius, 1.0 + float(step)); // quadratic spacing, at least one new pixel per step
            const int2 offset = int2(round(omega * distancePixels));
            const int2 pixel0 = center + offset;
            const int2 pixel1 = center - offset;
            if (all(pixel0 >= 0) && all(pixel0 <= maxPixel)) {
                const float d0 = depth.Load(int3(pixel0, 0));
                if (d0 > 0.0) {
                    const float3 delta = worldPosition(pixel0, d0) - p;
                    const float dist = length(delta);
                    const float weight = saturate(dist * pc.falloffMul + pc.falloffAdd);
                    horizonCos0 = max(horizonCos0, lerp(lowHorizonCos0, dot(delta, v) / max(dist, 1e-6), weight));
                }
            }
            if (all(pixel1 >= 0) && all(pixel1 <= maxPixel)) {
                const float d1 = depth.Load(int3(pixel1, 0));
                if (d1 > 0.0) {
                    const float3 delta = worldPosition(pixel1, d1) - p;
                    const float dist = length(delta);
                    const float weight = saturate(dist * pc.falloffMul + pc.falloffAdd);
                    horizonCos1 = max(horizonCos1, lerp(lowHorizonCos1, dot(delta, v) / max(dist, 1e-6), weight));
                }
            }
        }
        float h0 = -fastAcos(horizonCos1);
        float h1 = fastAcos(horizonCos0);
        h0 = angleN + clamp(h0 - angleN, -HALF_PI, HALF_PI);
        h1 = angleN + clamp(h1 - angleN, -HALF_PI, HALF_PI);
        // A horizon within ANGLE_BIAS of the tangent plane does not count: samples on a flat surface land a little off the slice (the offsets are whole
        // pixels, the depth has a normal error), and without the bias an open plane would come out a few percent dark.
        h0 = min(h0 + ANGLE_BIAS, angleN);
        h1 = max(h1 - ANGLE_BIAS, angleN);
        h0 = max(h0, angleN - HALF_PI);
        h1 = min(h1, angleN + HALF_PI);
        const float sinN = sin(angleN);
        const float iarc0 = (cosNorm + 2.0 * h0 * sinN - cos(2.0 * h0 - angleN)) * 0.25;
        const float iarc1 = (cosNorm + 2.0 * h1 * sinN - cos(2.0 * h1 - angleN)) * 0.25;
        visibility += projectedLength * (iarc0 + iarc1);
    }
    visibility = saturate(visibility / float(SLICES));
    raw[id.xy] = pow(visibility, pc.power);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csDenoise(uint3 id : SV_DispatchThreadID) {
    if (id.x >= pc.halfWidth || id.y >= pc.halfHeight) {
        return;
    }
    const int2 maxPixel = int2(pc.fullWidth, pc.fullHeight) - 1;
    const int2 maxHalf = int2(pc.halfWidth, pc.halfHeight) - 1;
    const float dc = depth.Load(int3(min(int2(id.xy) * 2, maxPixel), 0));
    if (dc <= 0.0) {
        blurred[id.xy] = 1.0;
        return;
    }
    const float tc = linearDepth(dc);
    const float sigma = 0.02 * tc + 0.02;
    float sum = 0.0;
    float weights = 0.0;
    for (int y = -2; y <= 2; ++y) {
        for (int x = -2; x <= 2; ++x) {
            const int2 q = clamp(int2(id.xy) + int2(x, y), 0, maxHalf);
            const float dq = depth.Load(int3(min(q * 2, maxPixel), 0));
            if (dq <= 0.0) {
                continue;
            }
            const float dt = (linearDepth(dq) - tc) / sigma;
            const float w = exp(-dt * dt) * (1.0 - 0.1 * float(abs(x) + abs(y)));
            sum += raw[q] * w;
            weights += w;
        }
    }
    blurred[id.xy] = weights > 0.0 ? sum / weights : raw[id.xy];
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csUpsample(uint3 id : SV_DispatchThreadID) {
    if (id.x >= pc.fullWidth || id.y >= pc.fullHeight) {
        return;
    }
    const float d = depth.Load(int3(id.xy, 0));
    if (d <= 0.0) {
        result[id.xy] = 1.0;
        return;
    }
    const float t = linearDepth(d);
    const float sigma = 0.02 * t + 0.02;
    const int2 maxPixel = int2(pc.fullWidth, pc.fullHeight) - 1;
    const int2 maxHalf = int2(pc.halfWidth, pc.halfHeight) - 1;
    // half texel j has its centre at full pixel 2j + 1 (corner coordinates) and stands for the pixel 2j
    const float2 position = (float2(id.xy) + 0.5) * 0.5 - 0.5;
    const int2 base = int2(floor(position));
    const float2 f = position - float2(base);
    float sum = 0.0;
    float weights = 0.0;
    for (int i = 0; i < 4; ++i) {
        const int2 q = int2(i & 1, i >> 1);
        const float bilinear = (q.x == 0 ? 1.0 - f.x : f.x) * (q.y == 0 ? 1.0 - f.y : f.y);
        const int2 texel = clamp(base + q, 0, maxHalf);
        const float dq = depth.Load(int3(min(texel * 2, maxPixel), 0));
        const float dt = dq > 0.0 ? (linearDepth(dq) - t) / sigma : 100.0;
        const float w = bilinear * exp(-dt * dt) + 1e-5;
        sum += blurred[texel] * w;
        weights += w;
    }
    result[id.xy] = sum / weights;
}
