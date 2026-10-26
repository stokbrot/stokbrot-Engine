// Depth pyramid for the occlusion culling (Task 10.4, decision 084). Level 0 is the depth buffer of the pre-pass (reversed-Z: larger = nearer),
// every further level keeps the minimum of the 2x2 texels below it, i.e. the farthest surface of the area (an object whose nearest point is behind
// that value is hidden). An odd source size adds the extra row or column to the last destination texel so no source texel is left out.

struct HizPush {
    uint srcWidth;
    uint srcHeight;
    uint dstWidth;
    uint dstHeight;
};
[[vk::push_constant]] HizPush pc;

[[vk::binding(0, 0)]] Texture2D<float> depth;
[[vk::binding(1, 0)]] [format("r32f")] RWTexture2D<float> dst;
[[vk::binding(2, 0)]] [format("r32f")] RWTexture2D<float> src;

[shader("compute")]
[numthreads(8, 8, 1)]
void csHizCopy(uint3 id : SV_DispatchThreadID) {
    if (id.x >= pc.dstWidth || id.y >= pc.dstHeight) {
        return;
    }
    dst[id.xy] = depth.Load(int3(id.xy, 0));
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csHizDown(uint3 id : SV_DispatchThreadID) {
    if (id.x >= pc.dstWidth || id.y >= pc.dstHeight) {
        return;
    }
    const uint2 base = id.xy * 2;
    const uint x1 = (id.x == pc.dstWidth - 1 && (pc.srcWidth & 1) != 0) ? base.x + 2 : base.x + 1;
    const uint y1 = (id.y == pc.dstHeight - 1 && (pc.srcHeight & 1) != 0) ? base.y + 2 : base.y + 1;
    float result = 1.0;
    for (uint y = base.y; y <= min(y1, pc.srcHeight - 1); ++y) {
        for (uint x = base.x; x <= min(x1, pc.srcWidth - 1); ++x) {
            result = min(result, src[uint2(x, y)]);
        }
    }
    dst[id.xy] = result;
}

// Task 11.8b (decision 102): the same pyramid with the MAXIMUM of the 2x2 texels, i.e. the nearest surface of the area (reversed-Z: larger = nearer). The
// screen-space reflection ray march skips a cell while the ray is in front of this value.
[shader("compute")]
[numthreads(8, 8, 1)]
void csHizDownMax(uint3 id : SV_DispatchThreadID) {
    if (id.x >= pc.dstWidth || id.y >= pc.dstHeight) {
        return;
    }
    const uint2 base = id.xy * 2;
    const uint x1 = (id.x == pc.dstWidth - 1 && (pc.srcWidth & 1) != 0) ? base.x + 2 : base.x + 1;
    const uint y1 = (id.y == pc.dstHeight - 1 && (pc.srcHeight & 1) != 0) ? base.y + 2 : base.y + 1;
    float result = 0.0;
    for (uint y = base.y; y <= min(y1, pc.srcHeight - 1); ++y) {
        for (uint x = base.x; x <= min(x1, pc.srcWidth - 1); ++x) {
            result = max(result, src[uint2(x, y)]);
        }
    }
    dst[id.xy] = result;
}
