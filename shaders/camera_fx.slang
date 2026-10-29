// Camera effects of the scene target (Task 13.2b, decision 129): depth of field and motion blur, both run on the HDR scene target before TAA.
// DoF: csDown (half-res colour + signed circle of confusion), csGather (half-res far and near fields), csComposite (full-res, in place).
// Motion blur: csTileMax (largest velocity per 16x16 tile), csCopy (scene target -> scratch), csBlur (a gather along the velocity, in place).
// The circle of confusion is the thin-lens formula in metres (focus distance S, focal length f, f-number N), turned into pixels through the sensor
// height. It is a radius in full-resolution pixels: positive behind the focus plane (far), negative in front of it (near). The view model
// (depth >= pc.viewModelDepth) is never blurred and never blurs anything.

struct FxPush {
    uint width;  // the scene target
    uint height;
    uint halfWidth;
    uint halfHeight;
    float focusDistance; // metres
    float focalLength;   // metres
    float aperture;      // f-number
    float sensorHeight;  // metres
    float nearPlane;
    float farPlane;
    float maxCoc;         // the largest circle of confusion radius, pixels
    float viewModelDepth; // depth >= this belongs to the view model (2 = none)
    float shutter;        // fraction of the frame time the shutter is open (velocity scale)
    float maxBlur;        // the longest motion blur, pixels
    uint samples;
    uint tilesWidth;
    uint tilesHeight;
    uint pad0;
    uint pad1;
    uint pad2;
};
[[vk::push_constant]] FxPush pc;

[[vk::binding(0, 0)]] Texture2D<float> depthTex;
[[vk::binding(1, 0)]] Texture2D<float2> velocityTex;
[[vk::binding(2, 0)]] [format("rgba16f")] RWTexture2D<float4> hdr;
[[vk::binding(3, 0)]] [format("rgba16f")] RWTexture2D<float4> scratch;
[[vk::binding(4, 0)]] [format("rgba16f")] RWTexture2D<float4> halfNear;  // rgb: near colour, a: coverage
[[vk::binding(5, 0)]] [format("rgba16f")] RWTexture2D<float4> halfFar;   // rgb: far colour
[[vk::binding(6, 0)]] [format("rgba16f")] RWTexture2D<float4> halfColor; // rgb: colour, a: circle of confusion radius
[[vk::binding(7, 0)]] [format("rg16f")] RWTexture2D<float2> tiles;

static const float PI = 3.14159265;

float linearDepth(float d) {
    return pc.nearPlane * pc.farPlane / (pc.nearPlane + d * (pc.farPlane - pc.nearPlane));
}

float cocRadius(float d) {
    if (d >= pc.viewModelDepth) {
        return 0.0;
    }
    const float z = linearDepth(d);
    const float f = pc.focalLength;
    const float s = max(pc.focusDistance, f * 1.01);
    const float diameter = f * f / (pc.aperture * (s - f)) * (z - s) / z; // metres on the sensor
    const float radius = 0.5 * diameter / pc.sensorHeight * float(pc.height);
    return clamp(radius, -pc.maxCoc, pc.maxCoc);
}

int2 clampHalf(int2 p) {
    return clamp(p, int2(0, 0), int2(int(pc.halfWidth) - 1, int(pc.halfHeight) - 1));
}
int2 clampFull(int2 p) {
    return clamp(p, int2(0, 0), int2(int(pc.width) - 1, int(pc.height) - 1));
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csDown(uint3 id : SV_DispatchThreadID) {
    if (id.x >= pc.halfWidth || id.y >= pc.halfHeight) {
        return;
    }
    float3 sum = float3(0, 0, 0);
    float weights = 0.0;
    float coc = 0.0;
    for (int i = 0; i < 4; ++i) {
        const int2 p = clampFull(int2(id.xy) * 2 + int2(i & 1, i >> 1));
        const float3 c = hdr[p].rgb;
        const float w = 1.0 / (1.0 + dot(c, float3(0.2126, 0.7152, 0.0722))); // tames fireflies
        sum += c * w;
        weights += w;
        coc += cocRadius(depthTex.Load(int3(p, 0)));
    }
    halfColor[id.xy] = float4(sum / weights, coc * 0.25);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csGather(uint3 id : SV_DispatchThreadID) {
    if (id.x >= pc.halfWidth || id.y >= pc.halfHeight) {
        return;
    }
    const float4 center = halfColor[id.xy];
    const float reach = max(pc.maxCoc, 1.0); // full-resolution pixels
    const float n = float(pc.samples);
    float3 farSum = center.rgb * max(center.a, 0.0 + 0.0001);
    float farWeight = max(center.a, 0.0 + 0.0001);
    float3 nearSum = float3(0, 0, 0);
    float nearWeight = 0.0;
    float nearCover = 0.0;
    if (center.a < 0.0) {
        farSum = float3(0, 0, 0);
        farWeight = 0.0;
    }
    for (uint i = 0; i < pc.samples; ++i) {
        const float angle = float(i) * 2.3999632;
        const float radius = reach * sqrt((float(i) + 0.5) / n);
        const float2 offset = float2(cos(angle), sin(angle)) * radius; // full-resolution pixels
        const float4 s = halfColor[clampHalf(int2(id.xy) + int2(round(offset * 0.5)))];
        if (s.a > 0.0) {
            const float w = saturate(s.a - radius + 1.0);
            farSum += s.rgb * w;
            farWeight += w;
        } else if (s.a < 0.0) {
            const float r = -s.a;
            const float cover = saturate(r - radius + 1.0);
            const float area = max(r, 1.0) * max(r, 1.0);
            nearSum += s.rgb * cover / area;
            nearWeight += cover / area;
            nearCover += cover * (reach * reach) / (n * area);
        }
    }
    halfFar[id.xy] = float4(farWeight > 0.0 ? farSum / farWeight : center.rgb, 1.0);
    halfNear[id.xy] = float4(nearWeight > 0.0 ? nearSum / nearWeight : center.rgb, saturate(nearCover));
}

float4 bilinear(RWTexture2D<float4> tex, float2 uv) {
    const float2 p = uv * float2(pc.halfWidth, pc.halfHeight) - 0.5;
    const int2 p0 = int2(floor(p));
    const float2 f = p - floor(p);
    const float4 a = tex[clampHalf(p0)];
    const float4 b = tex[clampHalf(p0 + int2(1, 0))];
    const float4 c = tex[clampHalf(p0 + int2(0, 1))];
    const float4 d = tex[clampHalf(p0 + int2(1, 1))];
    return lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csComposite(uint3 id : SV_DispatchThreadID) {
    if (id.x >= pc.width || id.y >= pc.height) {
        return;
    }
    const float d = depthTex.Load(int3(id.xy, 0));
    if (d >= pc.viewModelDepth) {
        return;
    }
    const float2 uv = (float2(id.xy) + 0.5) / float2(pc.width, pc.height);
    float3 color = hdr[id.xy].rgb;
    const float coc = cocRadius(d);
    if (coc > 0.0) {
        color = lerp(color, bilinear(halfFar, uv).rgb, saturate(coc));
    }
    const float4 near = bilinear(halfNear, uv);
    color = lerp(color, near.rgb, saturate(near.a));
    hdr[id.xy] = float4(color, hdr[id.xy].a);
}

groupshared float2 tileVelocity[256];

[shader("compute")]
[numthreads(16, 16, 1)]
void csTileMax(uint3 group : SV_GroupID, uint3 local : SV_GroupThreadID, uint index : SV_GroupIndex) {
    const int2 p = clampFull(int2(group.xy * 16 + local.xy));
    float2 v = velocityTex.Load(int3(p, 0)) * float2(pc.width, pc.height) * pc.shutter;
    if (depthTex.Load(int3(p, 0)) >= pc.viewModelDepth) {
        v = float2(0, 0);
    }
    tileVelocity[index] = v;
    GroupMemoryBarrierWithGroupSync();
    for (uint stride = 128; stride > 0; stride >>= 1) {
        if (index < stride) {
            const float2 other = tileVelocity[index + stride];
            if (dot(other, other) > dot(tileVelocity[index], tileVelocity[index])) {
                tileVelocity[index] = other;
            }
        }
        GroupMemoryBarrierWithGroupSync();
    }
    if (index == 0) {
        tiles[group.xy] = tileVelocity[0];
    }
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csCopy(uint3 id : SV_DispatchThreadID) {
    if (id.x >= pc.width || id.y >= pc.height) {
        return;
    }
    scratch[id.xy] = hdr[id.xy];
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csBlur(uint3 id : SV_DispatchThreadID) {
    if (id.x >= pc.width || id.y >= pc.height) {
        return;
    }
    const float2 size = float2(pc.width, pc.height);
    const float depthC = depthTex.Load(int3(id.xy, 0));
    if (depthC >= pc.viewModelDepth) {
        return;
    }
    // the fastest motion of the 3x3 tiles around: nothing to do where everything is nearly still
    const int2 tile = int2(id.xy) / 16;
    float fastest = 0.0;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            const int2 t = clamp(tile + int2(x, y), int2(0, 0), int2(int(pc.tilesWidth) - 1, int(pc.tilesHeight) - 1));
            fastest = max(fastest, length(tiles[t]));
        }
    }
    if (fastest < 0.75) {
        return;
    }
    float2 vC = velocityTex.Load(int3(id.xy, 0)) * size * pc.shutter;
    float lenC = length(vC);
    if (lenC > pc.maxBlur) {
        vC *= pc.maxBlur / lenC;
        lenC = pc.maxBlur;
    }
    const float zC = linearDepth(depthC);
    float3 sum = float3(0, 0, 0);
    float weights = 0.0;
    for (uint i = 0; i < pc.samples; ++i) {
        const float t = (float(i) + 0.5) / float(pc.samples) - 0.5;
        const int2 p = clampFull(int2(float2(id.xy) + 0.5 + vC * t));
        const float depthS = depthTex.Load(int3(p, 0));
        if (depthS >= pc.viewModelDepth) {
            continue;
        }
        float2 vS = velocityTex.Load(int3(p, 0)) * size * pc.shutter;
        const float lenS = min(length(vS), pc.maxBlur);
        const float dist = abs(t) * lenC;
        const float front = saturate((zC - linearDepth(depthS)) / (0.1 * zC + 0.01) + 0.5);
        const float w = front * saturate(lenS - dist + 1.0) + (1.0 - front) * saturate(lenC - dist + 1.0);
        sum += scratch[p].rgb * w;
        weights += w;
    }
    if (weights > 0.001) {
        hdr[id.xy] = float4(sum / weights, hdr[id.xy].a);
    }
}
