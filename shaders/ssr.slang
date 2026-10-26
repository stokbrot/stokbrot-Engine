// Screen-space reflections, the history of the previous frame (Task 11.8b, decision 102). The ray march itself runs in the lit shader (pbr.slang), which
// knows the normal and the roughness of its fragment; this file keeps the colour it reflects: the scene target after the opaque draws and the particles,
// copied into a mip chain (csCopy, then csDown for every further level: a 2x2 box) that the next frame's rays sample with a level that grows with the
// roughness and the length of the ray.

struct SsrPush {
    uint srcWidth;
    uint srcHeight;
    uint dstWidth;
    uint dstHeight;
    float scale; // csCopy only: the history keeps scene-referred radiance, so the exposure of the frame is divided out here
    uint pad0;
    uint pad1;
    uint pad2;
};
[[vk::push_constant]] SsrPush pc;

[[vk::binding(0, 0)]] Texture2D<float4> scene;
[[vk::binding(1, 0)]] [format("rgba16f")] RWTexture2D<float4> dst;
[[vk::binding(2, 0)]] [format("rgba16f")] RWTexture2D<float4> src;

float4 tidy(float4 c) { // no NaN or infinity into the history (they would live on for ever through the reflections of reflections)
    return float4(clamp(c.rgb, float3(0.0, 0.0, 0.0), float3(60000.0, 60000.0, 60000.0)), 1.0);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csCopy(uint3 id : SV_DispatchThreadID) {
    if (id.x >= pc.dstWidth || id.y >= pc.dstHeight) {
        return;
    }
    dst[id.xy] = tidy(scene.Load(int3(id.xy, 0)) * pc.scale);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csDown(uint3 id : SV_DispatchThreadID) {
    if (id.x >= pc.dstWidth || id.y >= pc.dstHeight) {
        return;
    }
    const uint2 base = id.xy * 2;
    const uint2 last = uint2(pc.srcWidth - 1, pc.srcHeight - 1);
    const float4 sum = src[min(base, last)] + src[min(base + uint2(1, 0), last)] + src[min(base + uint2(0, 1), last)] + src[min(base + uint2(1, 1), last)];
    dst[id.xy] = tidy(sum * 0.25);
}
