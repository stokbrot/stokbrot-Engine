// Dear ImGui overlay (Task 2.12b). Like mesh.slang the vertex shader pulls its vertices from a buffer whose GPU address arrives
// in a push constant: ImDrawVert is 5 four-byte words (position xy, uv, packed RGBA8 colour with R in the low byte), read as
// floats so no struct padding can creep in. The index buffer (16-bit) drives SV_VertexID. The target is the UNORM view of the
// sRGB target: ImGui colours are already gamma-encoded, so nothing is converted here. Texture slot is the bindless index (2.10).

struct PushConstants {
    float2 scale;     // 2 / display size
    float2 translate; // -1 - display origin * scale
    float *vertices;  // GPU address of the first vertex of the draw
    uint textureIndex;
    uint srgbTexture;  // 1: the texture is sRGB (the sampler decoded it), encode it again
};
[[vk::push_constant]] PushConstants pc;

[[vk::binding(0, 0)]] Texture2D<float4> textures[]; // the renderer's bindless texture table
[[vk::binding(0, 1)]] SamplerState linearSampler;

struct VsOut {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
    float4 color : COLOR0;
    nointerpolation uint textureIndex : TEXCOORD1;
};

[shader("vertex")]
VsOut vsMain(uint vertexId : SV_VertexID) {
    float *v = pc.vertices + vertexId * 5;
    const uint packed = asuint(v[4]);
    VsOut output;
    output.position = float4(float2(v[0], v[1]) * pc.scale + pc.translate, 0.0, 1.0);
    output.uv = float2(v[2], v[3]);
    output.color = float4(float(packed & 0xFFu), float((packed >> 8) & 0xFFu), float((packed >> 16) & 0xFFu), float(packed >> 24)) / 255.0;
    output.textureIndex = pc.textureIndex;
    return output;
}

[shader("fragment")]
float4 fsMain(VsOut input) : SV_Target {
    float4 texel = textures[NonUniformResourceIndex(input.textureIndex)].Sample(linearSampler, input.uv);
    if (pc.srgbTexture != 0) {
        const float3 low = texel.rgb * 12.92;
        const float3 high = 1.055 * pow(max(texel.rgb, 0.0), 1.0 / 2.4) - 0.055;
        texel.rgb = select(texel.rgb <= 0.0031308, low, high);
    }
    return input.color * texel;
}
