// Trivial shader for the build step (Task 0.3): one fullscreen triangle, flat color.
// Entry points are marked with [shader(...)], so slangc needs no -entry/-stage flags.

struct VsOut {
    float4 position : SV_Position;
};

[shader("vertex")]
VsOut vsMain(uint vertexId : SV_VertexID) {
    // vertices (-1,-1) (3,-1) (-1,3) cover the whole screen
    float2 uv = float2((vertexId << 1) & 2, vertexId & 2);
    VsOut output;
    output.position = float4(uv * 2.0 - 1.0, 0.0, 1.0);
    return output;
}

[shader("fragment")]
float4 fsMain() : SV_Target {
    return float4(1.0, 0.5, 0.0, 1.0);
}
