// GPU skinning (Task 7.8c, decision 055): one thread per vertex of a skinned mesh. Reads the mesh's static vertices (12 floats: position,
// normal, uv, tangent), its skin stream (6 words: four joint indices as 16-bit pairs, four weights) and the draw's palette of skin matrices
// (16 floats per joint, column-major, model * inverse bind), and writes the deformed vertex in the same 12-float layout to the frame's skinned
// vertex buffer. Every mesh, depth and shadow shader then pulls from that buffer exactly as from a static mesh, so none of them knows about
// skinning. Vertices without weights are copied unchanged. Normals and tangents use the matrix's 3x3 part (right for rotations and uniform
// scale, which is what animation produces).

struct SkinPush {
    float *source;   // the mesh's vertices
    uint *skin;      // the mesh's skin stream
    float *palette;  // this draw's skin matrices
    float *target;   // the skinned copy of the vertices
    uint vertexCount;
    uint pad;
};
[[vk::push_constant]] SkinPush pc;

float3 safeNormalize(float3 v) {
    const float l2 = dot(v, v);
    return l2 > 1e-20 ? v * rsqrt(l2) : float3(0, 0, 0);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void csSkin(uint3 id : SV_DispatchThreadID) {
    if (id.x >= pc.vertexCount) {
        return;
    }
    float *v = pc.source + id.x * 12;
    float *o = pc.target + id.x * 12;
    uint *s = pc.skin + id.x * 6;
    const uint packed01 = s[0];
    const uint packed23 = s[1];
    const uint4 joints = uint4(packed01 & 0xffffu, packed01 >> 16, packed23 & 0xffffu, packed23 >> 16);
    const float4 weights = float4(asfloat(s[2]), asfloat(s[3]), asfloat(s[4]), asfloat(s[5]));

    const float3 position = float3(v[0], v[1], v[2]);
    const float3 normal = float3(v[3], v[4], v[5]);
    const float3 tangent = float3(v[8], v[9], v[10]);
    float3 skinnedPosition = float3(0, 0, 0);
    float3 skinnedNormal = float3(0, 0, 0);
    float3 skinnedTangent = float3(0, 0, 0);
    float total = 0.0;
    for (uint k = 0; k < 4; ++k) {
        const float w = weights[k];
        if (w <= 0.0) {
            continue;
        }
        float *m = pc.palette + joints[k] * 16;
        const float3 c0 = float3(m[0], m[1], m[2]);
        const float3 c1 = float3(m[4], m[5], m[6]);
        const float3 c2 = float3(m[8], m[9], m[10]);
        const float3 c3 = float3(m[12], m[13], m[14]);
        skinnedPosition += w * (c0 * position.x + c1 * position.y + c2 * position.z + c3);
        skinnedNormal += w * (c0 * normal.x + c1 * normal.y + c2 * normal.z);
        skinnedTangent += w * (c0 * tangent.x + c1 * tangent.y + c2 * tangent.z);
        total += w;
    }
    if (total <= 0.0) {
        skinnedPosition = position;
        skinnedNormal = normal;
        skinnedTangent = tangent;
    } else {
        skinnedNormal = safeNormalize(skinnedNormal);
        skinnedTangent = safeNormalize(skinnedTangent);
    }
    o[0] = skinnedPosition.x;
    o[1] = skinnedPosition.y;
    o[2] = skinnedPosition.z;
    o[3] = skinnedNormal.x;
    o[4] = skinnedNormal.y;
    o[5] = skinnedNormal.z;
    o[6] = v[6];
    o[7] = v[7];
    o[8] = skinnedTangent.x;
    o[9] = skinnedTangent.y;
    o[10] = skinnedTangent.z;
    o[11] = v[11];
}
