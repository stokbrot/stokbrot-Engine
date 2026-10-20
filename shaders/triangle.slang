// The hard-coded test triangle of Task 2.6: three vertices and colours baked into the shader, no vertex buffer.
// Colours are linear; the target is sRGB, so the hardware encodes them when it writes.

struct VsOut {
    float4 position : SV_Position;
    float3 color : COLOR0;
};

static const float2 POSITIONS[3] = {float2(0.0, -0.6), float2(0.6, 0.6), float2(-0.6, 0.6)}; // Vulkan: +y is down
static const float3 COLORS[3] = {float3(1.0, 0.0, 0.0), float3(0.0, 1.0, 0.0), float3(0.0, 0.0, 1.0)};

[shader("vertex")]
VsOut vsMain(uint vertexId : SV_VertexID) {
    VsOut output;
    output.position = float4(POSITIONS[vertexId], 0.0, 1.0);
    output.color = COLORS[vertexId];
    return output;
}

[shader("fragment")]
float4 fsMain(VsOut input) : SV_Target {
    return float4(input.color, 1.0);
}
