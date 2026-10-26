// What the mesh shaders (mesh.slang: unlit, pbr.slang: lit) share: the GPU records, the push constants, the bindless texture table and
// the vertex stage. Vertex pulling (Task 2.7, engine vertex since Task 3.3b): there is no vertex input state. The vertex shader reads the
// mesh's vertices straight from the buffer whose GPU address arrives in a push constant; the index buffer still drives the vertex id (the
// index value, SV_VertexID, plus the draw's vertexOffset, SV_StartVertexLocation). Each vertex is 12 floats (position xyz, normal xyz, uv,
// tangent xyzw), matching stok::MeshVertex / ModelVertex. Set 0 / set 1 are the bindless texture array and the sampler of the quad
// pipeline (the layout is shared).
//
// Task 5.1: the per-draw data (matrices, material index, flags) and the materials are two storage buffers read through their GPU
// addresses. Task 5.2 adds the scene record (camera, exposure, ambient) and the light array. DrawGpu, MaterialGpu, LightGpu and SceneGpu
// mirror the structs of the same name in engine/src/render/renderer.cpp (sizes asserted there).

#include "gpu_records.slang"

struct PushConstants {
    DrawGpu *draws;
    MaterialGpu *materials;
    float *vertices;           // GPU address of the vertex buffer
    SceneGpu *scene;
    LightGpu *lights;
    Atomic<uint> *overdraw;    // Task 5.3: counter of lit fragment invocations (written when viewFlags bit 1 is set)
    CullSource *sources;       // Task 10.3b: the per-instance table of the indirect draws (viewFlags bit 8)
    uint drawIndex;
    uint viewFlags;            // bit 0: normals view, bit 1: count the lit fragments, bit 2: wireframe colour, bits 4..7: lit debug view (pbr.slang),
                               // bit 8: indirect draw, bit 9: the task shader may cull meshlets by their normal cone (single sided), bit 10: count meshlets
    MeshletTables *meshlets;   // Task 10.6: the task and mesh stages (meshlet.slang) read their clusters from here
    uint *meshCommands;        //   the indirect commands of the bucket: word 3 of each is the instance slot (read through the draw index)
    uint *meshletStats;        //   counters: meshlets tested, culled, triangles emitted (written when viewFlags bit 10 is set)
    uint commandBase;          //   the first command of the bucket's list, counted in commands of 5 words
    uint pad0;
};
[[vk::push_constant]] PushConstants pc;

[[vk::binding(0, 0)]] Texture2D<float4> textures[];
[[vk::binding(0, 1)]] SamplerState colorSampler;

struct VsOut {
    float4 position : SV_Position;
    float3 objectNormal : TEXCOORD0;
    float3 worldNormal : TEXCOORD1;
    float2 uv : TEXCOORD2;
    float4 worldTangent : TEXCOORD3; // xyz: tangent in world space, w: bitangent sign
    float3 worldPosition : TEXCOORD4;
    nointerpolation uint drawId : TEXCOORD5; // the instance record of this draw (fragment stages read it instead of pc.drawIndex)
    float2 lightmapUv : TEXCOORD6;           // Task 11.9c: uv1 placed in the atlas (0 when the draw has no lightmap)
};

// The vertex stage's work for the vertex at `vertexIndex` of `vertices` (absolute, the draw's vertexOffset included); the mesh stage
// (meshlet.slang) calls it too, so both paths transform a vertex with the same code.
VsOut transformVertex(uint drawIndex, float *vertices, uint vertexIndex) {
    DrawGpu *draw = &pc.draws[drawIndex];
    float *v = vertices + vertexIndex * 12;
    const float3 normal = float3(v[3], v[4], v[5]);
    const float4 position = float4(v[0], v[1], v[2], 1.0);
    VsOut output;
    const float4 world = mul(draw->model, position);
    SceneGpu *scene = pc.scene;
    output.position = (draw->flags & 2u) != 0 ? mul(scene->viewModelViewProj, world) : mul(scene->viewProj, world);
    output.objectNormal = normal;
    output.worldNormal = float3(draw->normalMatrix0.x * normal.x + draw->normalMatrix1.x * normal.y + draw->normalMatrix2.x * normal.z,
                                draw->normalMatrix0.y * normal.x + draw->normalMatrix1.y * normal.y + draw->normalMatrix2.y * normal.z,
                                draw->normalMatrix0.z * normal.x + draw->normalMatrix1.z * normal.y + draw->normalMatrix2.z * normal.z);
    output.uv = float2(v[6], v[7]);
    output.worldTangent = float4(mul(draw->model, float4(v[8], v[9], v[10], 0.0)).xyz, v[11]);
    output.worldPosition = world.xyz;
    output.drawId = drawIndex;
    output.lightmapUv = float2(0.0, 0.0);
    if (draw->lightmap >= 0) {
        output.lightmapUv = draw->lightmapUv[vertexIndex] * draw->lightmapScaleOffset.xy + draw->lightmapScaleOffset.zw;
    }
    return output;
}

[shader("vertex")]
VsOut vsMain(uint vertexId : SV_VertexID, uint baseVertex : SV_StartVertexLocation, uint instanceId : SV_InstanceID, uint baseInstance : SV_StartInstanceLocation) {
    // Task 10.3b: an indirect draw carries its instance record in firstInstance (viewFlags bit 8) and pulls from its own mesh's vertices
    uint drawIndex = pc.drawIndex;
    float *vertices = pc.vertices;
    if ((pc.viewFlags & 0x100u) != 0) {
        drawIndex = instanceId + baseInstance;
        vertices = pc.sources[drawIndex].vertices;
    }
    // Slang gives SV_VertexID the D3D meaning (the index without the draw's vertexOffset); vertex pulling needs both.
    return transformVertex(drawIndex, vertices, vertexId + baseVertex);
}
