// The shadow atlas inset (Task 5.6, RenderView::shadow.showAtlas): a full-screen triangle drawn into a corner viewport that shows the atlas's
// depth. Perspective depth is nearly 1 everywhere, so what is shown is (1 - depth) stretched: the nearer the caster to its light, the brighter;
// untouched texels are black. The atlas is the set 2 binding 2 of the lit shader's layout.

[[vk::binding(2, 2)]] Texture2D<float> shadowAtlas;

struct AtlasViewVsOut {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

[shader("vertex")]
AtlasViewVsOut vsAtlasView(uint vertexId : SV_VertexID) {
    const float2 uv = float2(float((vertexId << 1) & 2), float(vertexId & 2));
    AtlasViewVsOut output;
    output.position = float4(uv * 2.0 - 1.0, 0.0, 1.0);
    output.uv = uv;
    return output;
}

[shader("fragment")]
float4 fsAtlasView(AtlasViewVsOut input) : SV_Target {
    uint width, height;
    shadowAtlas.GetDimensions(width, height);
    const float2 uv = saturate(input.uv);
    const int2 texel = min(int2(uv * float2(width, height)), int2(int(width) - 1, int(height) - 1));
    const float depth = shadowAtlas.Load(int3(texel, 0));
    const bool border = any(uv < 0.004) || any(uv > 0.996);
    const float v = border ? 1.0 : saturate((1.0 - depth) * 20.0);
    return float4(v, v, v, 1.0);
}
