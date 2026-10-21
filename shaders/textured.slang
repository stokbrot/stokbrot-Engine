// Textured quad (Task 2.9): a unit quad in the XY plane made from the vertex id (no buffers), sampled from one texture with one
// sampler. Set 0 holds the texture, set 1 the sampler, so any texture can be drawn with any sampler. The texture is read in
// linear light (an sRGB texture is decoded by the hardware) and the sRGB target encodes the result again.

struct PushConstants {
    column_major float4x4 mvp; // viewProjection * model
    float2 uvScale;            // texture repeats (the sampler wraps)
    uint textureIndex;         // slot in the bindless texture array
    uint padding;
};
[[vk::push_constant]] PushConstants pc;

[[vk::binding(0, 0)]] Texture2D<float4> textures[]; // bindless: every texture of the renderer, picked by index
[[vk::binding(0, 1)]] SamplerState colorSampler;

struct VsOut {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
    nointerpolation uint textureIndex : TEXCOORD1;
};

static const float2 CORNERS[6] = {float2(-0.5, -0.5), float2(0.5, -0.5), float2(0.5, 0.5),
                                  float2(-0.5, -0.5), float2(0.5, 0.5),  float2(-0.5, 0.5)};

[shader("vertex")]
VsOut vsMain(uint vertexId : SV_VertexID) {
    const float2 corner = CORNERS[vertexId];
    VsOut output;
    output.position = mul(pc.mvp, float4(corner, 0.0, 1.0));
    output.uv = float2(corner.x + 0.5, 0.5 - corner.y) * pc.uvScale; // texture row 0 is the top of the quad
    output.textureIndex = pc.textureIndex;
    return output;
}

[shader("fragment")]
float4 fsMain(VsOut input) : SV_Target {
    return float4(textures[NonUniformResourceIndex(input.textureIndex)].Sample(colorSampler, input.uv).rgb, 1.0);
}
