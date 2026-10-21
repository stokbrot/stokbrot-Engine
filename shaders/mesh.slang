// Vertex pulling (Task 2.7, engine vertex since Task 3.3b): there is no vertex input state. The vertex shader reads the mesh's
// vertices straight from the buffer whose GPU address arrives in a push constant; the index buffer still drives the vertex id (the
// index value, SV_VertexID, plus the draw's vertexOffset, SV_StartVertexLocation). Each vertex is 12 floats (position xyz, normal xyz, uv, tangent xyzw), matching
// stok::MeshVertex / ModelVertex. Unlit: colour = baseColor * texture. The target is sRGB, so the hardware encodes when it writes.
// Set 0 / set 1 are the bindless texture array and the sampler of the quad pipeline (the layout is shared).

struct PushConstants {
    column_major float4x4 mvp; // viewProjection * model, column-major like GLM
    float4 baseColor;
    float *vertices;           // GPU address of the vertex buffer
    uint flags;                // bits 0..15: texture slot + 1 (0 = none); bit 16: axis colours; bit 17: normals view;
                               // bit 18: alpha mask, with the cutoff in bits 24..31 (1/255 steps)
    float normalMatrix[9];     // inverse transpose of the model's 3x3, column-major
};
[[vk::push_constant]] PushConstants pc;

[[vk::binding(0, 0)]] Texture2D<float4> textures[];
[[vk::binding(0, 1)]] SamplerState colorSampler;

struct VsOut {
    float4 position : SV_Position;
    float3 objectNormal : TEXCOORD0;
    float3 worldNormal : TEXCOORD1;
    float2 uv : TEXCOORD2;
};

[shader("vertex")]
VsOut vsMain(uint vertexId : SV_VertexID, uint baseVertex : SV_StartVertexLocation) {
    // Slang gives SV_VertexID the D3D meaning (the index without the draw's vertexOffset); vertex pulling needs both.
    float *v = pc.vertices + (vertexId + baseVertex) * 12;
    const float3 normal = float3(v[3], v[4], v[5]);
    VsOut output;
    output.position = mul(pc.mvp, float4(v[0], v[1], v[2], 1.0));
    output.objectNormal = normal;
    output.worldNormal = float3(pc.normalMatrix[0] * normal.x + pc.normalMatrix[3] * normal.y + pc.normalMatrix[6] * normal.z,
                                pc.normalMatrix[1] * normal.x + pc.normalMatrix[4] * normal.y + pc.normalMatrix[7] * normal.z,
                                pc.normalMatrix[2] * normal.x + pc.normalMatrix[5] * normal.y + pc.normalMatrix[8] * normal.z);
    output.uv = float2(v[6], v[7]);
    return output;
}

[shader("fragment")]
float4 fsMain(VsOut input) : SV_Target {
    float4 texel = float4(1.0, 1.0, 1.0, 1.0);
    const uint slot = pc.flags & 0xFFFFu;
    if (slot != 0) {
        texel = textures[NonUniformResourceIndex(slot - 1)].Sample(colorSampler, input.uv);
    }
    if ((pc.flags & (1u << 18)) != 0 && pc.baseColor.a * texel.a < float(pc.flags >> 24) / 255.0) {
        discard;
    }
    if ((pc.flags & (1u << 17)) != 0) {
        return float4(normalize(input.worldNormal) * 0.5 + 0.5, 1.0);
    }
    float3 color = pc.baseColor.rgb * texel.rgb;
    if ((pc.flags & (1u << 16)) != 0) {
        // the face colour of the test cube: the dominant axis of the normal; positive = that primary, negative = its complement
        const float3 n = input.objectNormal;
        const float3 a = abs(n);
        float3 axis = float3(0, 0, 1);
        float sign = n.z;
        if (a.x >= a.y && a.x >= a.z) {
            axis = float3(1, 0, 0);
            sign = n.x;
        } else if (a.y >= a.z) {
            axis = float3(0, 1, 0);
            sign = n.y;
        }
        color *= (sign >= 0.0) ? axis : float3(1, 1, 1) - axis;
    }
    return float4(color, 1.0);
}
