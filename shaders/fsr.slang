// FidelityFX Super Resolution 1 (Task 11.3, decision 094): EASU upscaling and RCAS sharpening, ported to Slang from AMD's ffx_fsr1.h
// (the float versions, gathers replaced by clamped loads), plus the render_scale debug view.
//
// Copyright (c) 2021 Advanced Micro Devices, Inc. All rights reserved.
//
// Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files (the
// "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish,
// distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to
// the following conditions:
//
// The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
// MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR
// ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
// SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
//
// Passes (set 0: 0 = the source picture (sampled), 1 = the destination (storage rgba16f, EASU and the checker only)):
//   csEasu    the HDR scene target (internal size) -> the upscaled picture (output size). EASU is meant for perceptual LDR input, so the
//             taps are compressed with c / (1 + max(c)) first and the result is expanded again (a reversible tonemap that keeps the order).
//   csChecker the debug view render_scale: a checkerboard whose cells are the internal pixels, at output size.
//   vsRcas / fsRcas  RCAS on the tonemapped 8-bit picture (read through a UNORM view, so the gamma-encoded values; the writes go through a
//             UNORM view too, so nothing is encoded twice). No denoise (FSR_RCAS_DENOISE off).

struct FsrPush {
    float4 con0; // EASU constants of FsrEasuCon
    float4 con1;
    float4 con2;
    float4 con3;
    float4 params; // x: RCAS attenuation 2^-stops
    uint4 sizes;   // xy: output size, zw: input size (the scene target)
};
[[vk::push_constant]] FsrPush pc;

[[vk::binding(0, 0)]] Texture2D<float4> source;
[[vk::binding(1, 0)]] [format("rgba16f")] RWTexture2D<float4> destination;

// ---- EASU ----

static const float MAX_RADIANCE = 65000.0;

float3 easuLoad(int2 p) {
    const int2 q = clamp(p, int2(0, 0), int2(pc.sizes.zw) - 1);
    const float3 c = clamp(source.Load(int3(q, 0)).rgb, 0.0, MAX_RADIANCE);
    return c / (1.0 + max(c.r, max(c.g, c.b)));
}

// luma times two, in two multiply-adds
float easuLuma(float3 c) {
    return c.b * 0.5 + (c.r * 0.5 + c.g);
}

void easuTap(inout float3 aC, inout float aW, float2 off, float2 dir, float2 len, float lob, float clp, float3 c) {
    float2 v;
    v.x = off.x * dir.x + off.y * dir.y;
    v.y = off.x * (-dir.y) + off.y * dir.x;
    v *= len;
    float d2 = v.x * v.x + v.y * v.y;
    d2 = min(d2, clp);
    float wB = 2.0 / 5.0 * d2 - 1.0;
    float wA = lob * d2 - 1.0;
    wB *= wB;
    wA *= wA;
    wB = 25.0 / 16.0 * wB - (25.0 / 16.0 - 1.0);
    const float w = wB * wA;
    aC += c * w;
    aW += w;
}

void easuSet(inout float2 dir, inout float len, float w, float lA, float lB, float lC, float lD, float lE) {
    float lenX = max(abs(lD - lC), abs(lC - lB));
    const float dirX = lD - lB;
    dir.x += dirX * w;
    lenX = saturate(abs(dirX) / max(lenX, 1e-9));
    lenX *= lenX;
    len += lenX * w;
    float lenY = max(abs(lE - lC), abs(lC - lA));
    const float dirY = lE - lA;
    dir.y += dirY * w;
    lenY = saturate(abs(dirY) / max(lenY, 1e-9));
    lenY *= lenY;
    len += lenY * w;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csEasu(uint3 id : SV_DispatchThreadID) {
    if (id.x >= pc.sizes.x || id.y >= pc.sizes.y) {
        return;
    }
    // position in input pixels (texel centres at integers); f is the texel at the top left of the four the output pixel lies between
    float2 pp = float2(id.xy) * pc.con0.xy + pc.con0.zw;
    const float2 fp = floor(pp);
    pp -= fp;
    const int2 base = int2(fp);
    //      b c
    //    e f g h
    //    i j k l
    //      n o
    const float3 bC = easuLoad(base + int2(0, -1));
    const float3 cC = easuLoad(base + int2(1, -1));
    const float3 eC = easuLoad(base + int2(-1, 0));
    const float3 fC = easuLoad(base + int2(0, 0));
    const float3 gC = easuLoad(base + int2(1, 0));
    const float3 hC = easuLoad(base + int2(2, 0));
    const float3 iC = easuLoad(base + int2(-1, 1));
    const float3 jC = easuLoad(base + int2(0, 1));
    const float3 kC = easuLoad(base + int2(1, 1));
    const float3 lC = easuLoad(base + int2(2, 1));
    const float3 nC = easuLoad(base + int2(0, 2));
    const float3 oC = easuLoad(base + int2(1, 2));
    const float bL = easuLuma(bC), cL = easuLuma(cC), eL = easuLuma(eC), fL = easuLuma(fC), gL = easuLuma(gC), hL = easuLuma(hC);
    const float iL = easuLuma(iC), jL = easuLuma(jC), kL = easuLuma(kC), lL = easuLuma(lC), nL = easuLuma(nC), oL = easuLuma(oC);

    // direction and length of the edge, accumulated for the four bilinear corners
    float2 dir = float2(0.0, 0.0);
    float len = 0.0;
    easuSet(dir, len, (1.0 - pp.x) * (1.0 - pp.y), bL, eL, fL, gL, jL);
    easuSet(dir, len, pp.x * (1.0 - pp.y), cL, fL, gL, hL, kL);
    easuSet(dir, len, (1.0 - pp.x) * pp.y, fL, iL, jL, kL, nL);
    easuSet(dir, len, pp.x * pp.y, gL, jL, kL, lL, oL);
    const float2 dir2 = dir * dir;
    float dirR = dir2.x + dir2.y;
    const bool zro = dirR < 1.0 / 32768.0;
    dirR = rsqrt(max(dirR, 1e-12));
    dirR = zro ? 1.0 : dirR;
    dir.x = zro ? 1.0 : dir.x;
    dir *= dirR;
    // {0 to 2} -> {0 to 1}, shaped with a square
    len = len * 0.5;
    len *= len;
    // stretch the kernel from 1 (vertical and horizontal) to sqrt(2) on diagonals
    const float stretch = (dir.x * dir.x + dir.y * dir.y) / max(abs(dir.x), abs(dir.y));
    const float2 len2 = float2(1.0 + (stretch - 1.0) * len, 1.0 - 0.5 * len);
    // the window shifts from +-sqrt(2) to slightly beyond 2 with the amount of edge
    const float lob = 0.5 + ((1.0 / 4.0 - 0.04) - 0.5) * len;
    const float clp = 1.0 / lob;

    float3 aC = float3(0.0, 0.0, 0.0);
    float aW = 0.0;
    easuTap(aC, aW, float2(0.0, -1.0) - pp, dir, len2, lob, clp, bC);
    easuTap(aC, aW, float2(1.0, -1.0) - pp, dir, len2, lob, clp, cC);
    easuTap(aC, aW, float2(-1.0, 1.0) - pp, dir, len2, lob, clp, iC);
    easuTap(aC, aW, float2(0.0, 1.0) - pp, dir, len2, lob, clp, jC);
    easuTap(aC, aW, float2(0.0, 0.0) - pp, dir, len2, lob, clp, fC);
    easuTap(aC, aW, float2(-1.0, 0.0) - pp, dir, len2, lob, clp, eC);
    easuTap(aC, aW, float2(1.0, 1.0) - pp, dir, len2, lob, clp, kC);
    easuTap(aC, aW, float2(2.0, 1.0) - pp, dir, len2, lob, clp, lC);
    easuTap(aC, aW, float2(2.0, 0.0) - pp, dir, len2, lob, clp, hC);
    easuTap(aC, aW, float2(1.0, 0.0) - pp, dir, len2, lob, clp, gC);
    easuTap(aC, aW, float2(1.0, 2.0) - pp, dir, len2, lob, clp, oC);
    easuTap(aC, aW, float2(0.0, 2.0) - pp, dir, len2, lob, clp, nC);
    // normalise and de-ring against the four nearest taps
    const float3 min4 = min(min(fC, gC), min(jC, kC));
    const float3 max4 = max(max(fC, gC), max(jC, kC));
    float3 pix = min(max4, max(min4, aC / max(aW, 1e-9)));
    // back from the compressed range
    const float peak = min(max(pix.r, max(pix.g, pix.b)), 1.0 - 1.0 / 65536.0);
    pix = pix / (1.0 - peak) * (peak > 0.0 ? 1.0 : 0.0);
    destination[id.xy] = float4(min(pix, MAX_RADIANCE), 1.0);
}

// ---- render_scale debug view ----

[shader("compute")]
[numthreads(8, 8, 1)]
void csChecker(uint3 id : SV_DispatchThreadID) {
    if (id.x >= pc.sizes.x || id.y >= pc.sizes.y) {
        return;
    }
    const float2 inputPixel = (float2(id.xy) + 0.5) * float2(pc.sizes.zw) / float2(pc.sizes.xy);
    const int2 cell = int2(floor(inputPixel));
    const float value = ((cell.x + cell.y) & 1) != 0 ? 0.75 : 0.25;
    destination[id.xy] = float4(value, value, value, 1.0);
}

// ---- RCAS ----

static const float RCAS_LIMIT = 0.25 - 1.0 / 16.0;

struct RcasVsOut {
    float4 position : SV_Position;
};

[shader("vertex")]
RcasVsOut vsRcas(uint vertexId : SV_VertexID) {
    const float2 uv = float2(float((vertexId << 1) & 2), float(vertexId & 2));
    RcasVsOut output;
    output.position = float4(uv * 2.0 - 1.0, 0.0, 1.0);
    return output;
}

float3 rcasLoad(int2 p) {
    return source.Load(int3(clamp(p, int2(0, 0), int2(pc.sizes.xy) - 1), 0)).rgb;
}

[shader("fragment")]
float4 fsRcas(RcasVsOut input) : SV_Target {
    const int2 sp = int2(input.position.xy);
    //    b
    //  d e f
    //    h
    const float3 b = rcasLoad(sp + int2(0, -1));
    const float3 d = rcasLoad(sp + int2(-1, 0));
    const float3 e = rcasLoad(sp);
    const float3 f = rcasLoad(sp + int2(1, 0));
    const float3 h = rcasLoad(sp + int2(0, 1));
    const float3 mn4 = min(min(min(b, d), f), h);
    const float3 mx4 = max(max(max(b, d), f), h);
    // the limiters: how far the lobe may go before the result clips
    const float3 hitMin = min(mn4, e) / (4.0 * max(mx4, 1e-6));
    const float3 hitMax = (1.0 - max(mx4, e)) / min(4.0 * mn4 - 4.0, -1e-6);
    const float3 lobeRgb = max(-hitMin, hitMax);
    const float lobe = max(-RCAS_LIMIT, min(max(lobeRgb.r, max(lobeRgb.g, lobeRgb.b)), 0.0)) * pc.params.x;
    const float rcpL = 1.0 / (4.0 * lobe + 1.0);
    const float3 result = (lobe * b + lobe * d + lobe * h + lobe * f + e) * rcpL;
    return float4(saturate(result), 1.0);
}
