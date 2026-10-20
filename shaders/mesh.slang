// Vertex pulling (Task 2.7): there is no vertex input state. The vertex shader reads the mesh's vertices straight from the
// buffer whose GPU address arrives in a push constant; the index buffer still drives SV_VertexID (it is the index value).
// Each vertex is 6 floats (position xyz, linear colour rgb), matching stok::MeshVertex. The target is sRGB, so the hardware
// encodes the colours when it writes.

struct PushConstants {
    column_major float4x4 mvp; // viewProjection * model, column-major like GLM
    float *vertices;           // GPU address of the vertex buffer
};
[[vk::push_constant]] PushConstants pc;

struct VsOut {
    float4 position : SV_Position;
    float3 color : COLOR0;
};

[shader("vertex")]
VsOut vsMain(uint vertexId : SV_VertexID) {
    float *v = pc.vertices + vertexId * 6;
    VsOut output;
    output.position = mul(pc.mvp, float4(v[0], v[1], v[2], 1.0));
    output.color = float3(v[3], v[4], v[5]);
    return output;
}

[shader("fragment")]
float4 fsMain(VsOut input) : SV_Target {
    return float4(input.color, 1.0);
}
