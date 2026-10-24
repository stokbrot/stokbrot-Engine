// The mesh stage of the meshlet path (Task 10.6, decision 086): writes the vertices and triangles of one meshlet through the same transformVertex()
// as the vertex stage. The fragment stages are the ones of the indexed path (pbr.slang, depth.slang), so images agree and the depth pre-pass and the
// lit pass (EQUAL) use bit-identical depths.

#include "lib/meshlet_common.slang"

[shader("mesh")]
[numthreads(64, 1, 1)]
[outputtopology("triangle")]
void msMain(uint tid : SV_GroupIndex, uint3 groupId : SV_GroupID, in payload TaskPayload payload, OutputVertices<VsOut, 64> vertices,
            OutputIndices<uint3, 124> triangles) {
    MeshletTables *tables = pc.meshlets;
    MeshletGpu *meshlet = &tables->meshlets[payload.meshlets[groupId.x]];
    SetMeshOutputCounts(meshlet->vertexCount, meshlet->triangleCount);
    if (tid < meshlet->vertexCount) {
        CullSource *source = &pc.sources[payload.slot];
        vertices[tid] = transformVertex(payload.slot, source->vertices, uint(int(tables->vertexIndices[meshlet->vertexOffset + tid]) + source->vertexOffset));
    }
    for (uint i = tid; i < meshlet->triangleCount; i += 64) {
        const uint packed = tables->triangles[meshlet->triangleOffset + i];
        triangles[i] = uint3(packed & 255u, (packed >> 8) & 255u, (packed >> 16) & 255u);
    }
}
