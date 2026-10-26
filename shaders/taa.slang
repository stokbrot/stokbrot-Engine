// Temporal anti-aliasing (Task 11.2, decision 093). Each frame is rendered with a different sub-pixel jitter (Task 11.1); this pass blends the
// new frame into a history that follows the motion vectors, so over a few frames every pixel averages many sub-pixel positions.
//   1. the motion of the pixel is taken from the nearest surface of its 3x3 (reversed-Z: the largest depth), so edges keep the foreground's motion;
//   2. the history is sampled where the pixel was last frame with a 5-tap Catmull-Rom filter (sharper than bilinear, no blur over time);
//   3. the history colour is clipped towards the mean of the current 3x3 neighbourhood (box of mean +- gamma * sigma in YCoCg), which removes
//      ghosts of what is no longer there;
//   4. new and history colour are mixed in linear light with a small share for the new one, each weighted by 1 / (1 + luminance) of its exposed
//      colour so a few very bright pixels do not flicker; the result is rounded to the nearest half float (the storage write may truncate).
// Pixels whose history falls outside the picture, or every pixel after a reset, take the current colour alone.
// Output: the resolved colour (the next frame's history, and what the post chain reads); its alpha keeps how much the clipping changed the history
// (0..1) or 2 where the history was rejected outright. csShow (the view taa_rejection) turns that into red (clipped), blue (rejected) and green
// (the pixel's motion, 1 = 8 pixels) in the scene target.

struct TaaPush {
    float2 outputSize;       // pixels of the output (and history)
    float2 inputSize;        // pixels of the scene target (smaller than the output with a render scale, Task 11.3)
    float2 jitter;           // this frame's jitter in input pixels (the sample a scene-target pixel holds sits this far from its centre)
    float currentWeight;     // the new frame's share in a converged pixel (0.1 = 10 %)
    float exposure;          // manual exposure (2^EV x render.exposure), times the adapted one when autoExposure is 1
    uint autoExposure;
    uint reset;              // 1: no history (first frame, resize, cut): the output is the current frame
    uint pad0;
    uint pad1;
};
[[vk::push_constant]] TaaPush pc;

[[vk::binding(0, 0)]] Texture2D<float4> current;   // the scene target (jittered)
[[vk::binding(1, 0)]] Texture2D<float2> velocity;  // UV units, uv_previous = uv - velocity (Task 11.1)
[[vk::binding(2, 0)]] Texture2D<float> depth;
[[vk::binding(3, 0)]] Texture2D<float4> history;   // last frame's output
[[vk::binding(4, 0)]] [format("rgba16f")] RWTexture2D<float4> output;
[[vk::binding(5, 0)]] SamplerState linearClamp;
[[vk::binding(6, 0)]] Texture2D<float> adaptedExposure; // 1x1, the post chain's auto exposure (read only with autoExposure)
[[vk::binding(7, 0)]] [format("rgba16f")] RWTexture2D<float4> picture; // the scene target, written by csShow only

float3 toYCoCg(float3 c) {
    return float3(0.25 * c.r + 0.5 * c.g + 0.25 * c.b, 0.5 * c.r - 0.5 * c.b, -0.25 * c.r + 0.5 * c.g - 0.25 * c.b);
}
float3 fromYCoCg(float3 c) {
    return float3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z);
}

// 5-tap Catmull-Rom (the corner taps of the 4x4 kernel are dropped; their weights are tiny), using bilinear taps to fetch 2x2 groups
float3 sampleCatmullRom(float2 uv, float2 size) {
    const float2 position = uv * size;
    const float2 center = floor(position - 0.5) + 0.5;
    const float2 f = position - center;
    const float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    const float2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    const float2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    const float2 w3 = f * f * (-0.5 + 0.5 * f);
    const float2 w12 = w1 + w2;
    const float2 tc0 = (center - 1.0) / size;
    const float2 tc3 = (center + 2.0) / size;
    const float2 tc12 = (center + w2 / w12) / size;
    float3 result = history.SampleLevel(linearClamp, float2(tc12.x, tc0.y), 0).rgb * (w12.x * w0.y);
    result += history.SampleLevel(linearClamp, float2(tc0.x, tc12.y), 0).rgb * (w0.x * w12.y);
    result += history.SampleLevel(linearClamp, float2(tc12.x, tc12.y), 0).rgb * (w12.x * w12.y);
    result += history.SampleLevel(linearClamp, float2(tc3.x, tc12.y), 0).rgb * (w3.x * w12.y);
    result += history.SampleLevel(linearClamp, float2(tc12.x, tc3.y), 0).rgb * (w12.x * w3.y);
    const float weight = w12.x * w0.y + w0.x * w12.y + w12.x * w12.y + w3.x * w12.y + w12.x * w3.y;
    return max(result / weight, 0.0);
}

// the nearest half float (round half to even on the 13 mantissa bits a half float does not have), so the storage write has nothing to round; below
// the half-float normal range (6e-5) the write may still truncate, which is invisible there
float3 roundToHalf(float3 c) {
    const uint3 bits = asuint(clamp(c, 0.0, 65504.0));
    return asfloat((bits + 0x0FFFu + ((bits >> 13) & 1u)) & ~0x1FFFu);
}

float luminance(float3 c) {
    return dot(c, float3(0.2126, 0.7152, 0.0722));
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csTaa(uint3 id : SV_DispatchThreadID) {
    if (id.x >= uint(pc.outputSize.x) || id.y >= uint(pc.outputSize.y)) {
        return;
    }
    const float2 uv = (float2(id.xy) + 0.5) / pc.outputSize;
    // the input pixel under this output pixel (the same one without a render scale)
    const int2 inputMax = int2(pc.inputSize) - 1;
    const int2 inputPixel = clamp(int2(uv * pc.inputSize), int2(0, 0), inputMax);
    const float exposure = pc.exposure * (pc.autoExposure != 0 ? adaptedExposure.Load(int3(0, 0, 0)) : 1.0);

    // the 3x3 of the current frame: neighbourhood statistics (exposed, luminance-weighted YCoCg) and the nearest depth
    float3 mean = 0.0, meanSquare = 0.0;
    float3 centerColor = 0.0;
    // Task 11.3: with a render scale the current colour is reconstructed: every input pixel of the 3x3 is weighted by how close the scene sample it
    // holds (its centre moved by the jitter) lies to this output pixel (a Gaussian over input pixels); at the full size it is the pixel itself
    const bool upscaling = any(pc.inputSize != pc.outputSize);
    const float2 outputInInput = (float2(id.xy) + 0.5) * pc.inputSize / pc.outputSize;
    float3 upscaled = 0.0;
    float upscaledWeight = 0.0;
    float nearest = -1.0;
    int2 nearestPixel = inputPixel;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            const int2 p = clamp(inputPixel + int2(x, y), int2(0, 0), inputMax);
            const float3 c = current.Load(int3(p, 0)).rgb;
            if (x == 0 && y == 0) {
                centerColor = c;
            }
            if (upscaling) {
                const float2 offset = float2(inputPixel + int2(x, y)) + 0.5 - pc.jitter - outputInInput;
                const float w = exp(-1.5 * dot(offset, offset));
                upscaled += c * w;
                upscaledWeight += w;
            }
            const float3 exposed = c * exposure;
            const float3 ycocg = toYCoCg(exposed / (1.0 + luminance(exposed)));
            mean += ycocg;
            meanSquare += ycocg * ycocg;
            const float d = depth.Load(int3(p, 0));
            if (d > nearest) {
                nearest = d;
                nearestPixel = p;
            }
        }
    }
    if (upscaling) {
        centerColor = upscaled / max(upscaledWeight, 1e-6);
    }
    mean /= 9.0;
    const float3 sigma = sqrt(max(meanSquare / 9.0 - mean * mean, 0.0));
    const float3 boxMin = mean - sigma;
    const float3 boxMax = mean + sigma;

    const float2 motion = velocity.Load(int3(nearestPixel, 0));
    const float2 historyUv = uv - motion;
    const bool offscreen = any(historyUv < 0.0) || any(historyUv > 1.0);

    float3 result = centerColor;
    float clipped = 0.0;
    if (pc.reset == 0 && !offscreen) {
        const float3 historyColor = sampleCatmullRom(historyUv, pc.outputSize);
        const float3 historyExposed = historyColor * exposure;
        const float3 historyMapped = toYCoCg(historyExposed / (1.0 + luminance(historyExposed)));
        // clip towards the mean: move along the line to the centre of the box until inside
        const float3 toHistory = historyMapped - mean;
        const float3 extent = max((boxMax - boxMin) * 0.5, 1e-5);
        const float3 unit = abs(toHistory / extent);
        const float outside = max(unit.x, max(unit.y, unit.z));
        float3 history = historyColor;
        if (outside > 1.0) {
            const float3 clippedMapped = mean + toHistory / outside;
            clipped = saturate(length(clippedMapped - historyMapped) * 4.0);
            const float3 unmapped = fromYCoCg(clippedMapped);
            history = unmapped / max(1.0 - luminance(unmapped), 1e-4) / exposure;
        }
        // mix in linear light, each colour weighted by 1 / (1 + luminance) of its exposed value (exact when both are the same colour)
        const float currentShare = pc.currentWeight / (1.0 + luminance(centerColor * exposure));
        const float historyShare = (1.0 - pc.currentWeight) / (1.0 + luminance(history * exposure));
        result = (centerColor * currentShare + history * historyShare) / (currentShare + historyShare);
    }
    // round to the nearest half float here: the storage write may truncate, which would darken the history a little every frame
    result = roundToHalf(result);
    output[id.xy] = float4(result, (offscreen || pc.reset != 0) ? 2.0 : clipped);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csShow(uint3 id : SV_DispatchThreadID) {
    if (id.x >= uint(pc.outputSize.x) || id.y >= uint(pc.outputSize.y)) {
        return;
    }
    const float state = output[id.xy].a;
    const int2 inputPixel = min(int2((float2(id.xy) + 0.5) / pc.outputSize * pc.inputSize), int2(pc.inputSize) - 1);
    const float motionPixels = length(velocity.Load(int3(inputPixel, 0)) * pc.outputSize);
    picture[id.xy] = float4(state > 1.5 ? 0.0 : state, saturate(motionPixels / 8.0), state > 1.5 ? 1.0 : 0.0, 1.0);
}
