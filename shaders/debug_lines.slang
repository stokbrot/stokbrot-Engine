// Debug lines (Task 7.2): a line list whose vertices are pulled from a buffer address in the push constants. A vertex is four
// 4-byte words: position xyz, then the colour as RGBA8 with R in the low byte (sRGB values; decoded to linear here, the target
// is sRGB again at the end). Drawn into the HDR scene target after the meshes, with or without the depth test.

struct PushConstants {
    column_major float4x4 viewProjection;
    float *vertices; // GPU address of the first vertex of the draw (SV_VertexID does not include a base vertex)
};
[[vk::push_constant]] PushConstants pc;

struct VsOut {
    float4 position : SV_Position;
    float4 color : COLOR0;
};

float3 srgbToLinear(float3 c) {
    const float3 low = c / 12.92;
    const float3 high = pow((c + 0.055) / 1.055, 2.4);
    return select(c <= 0.04045, low, high);
}

[shader("vertex")]
VsOut vsMain(uint vertexId : SV_VertexID) {
    float *v = pc.vertices + vertexId * 4;
    const uint packed = asuint(v[3]);
    const float4 rgba = float4(float(packed & 0xFFu), float((packed >> 8) & 0xFFu), float((packed >> 16) & 0xFFu), float(packed >> 24)) / 255.0;
    VsOut output;
    output.position = mul(pc.viewProjection, float4(v[0], v[1], v[2], 1.0));
    output.color = float4(srgbToLinear(rgba.rgb), rgba.a);
    return output;
}

[shader("fragment")]
float4 fsMain(VsOut input) : SV_Target {
    return input.color;
}
