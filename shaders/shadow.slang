// The shadow passes (Task 5.5, 5.6): the casters drawn depth-only into one layer of the cascade array or one tile of the shadow atlas. The vertex
// stage projects with the matrix of the scene record that the push constant viewFlags names; the fragment stage only cuts the holes of alpha-masked
// materials (foliage), sampling the base colour at mip 0 so no derivatives are needed. Shares the records and the vertex pulling with the lit
// shaders (lib/mesh_common.slang).

#include "lib/mesh_common.slang"

struct ShadowVsOut {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

[shader("vertex")]
ShadowVsOut vsShadow(uint vertexId : SV_VertexID, uint baseVertex : SV_StartVertexLocation) {
    const DrawGpu draw = pc.draws[pc.drawIndex];
    float *v = pc.vertices + (vertexId + baseVertex) * 12;
    ShadowVsOut output;
    // viewFlags: a cascade index, or 0x100 + a tile of the shadow atlas (Task 5.6)
    const bool atlas = (pc.viewFlags & 0x100u) != 0;
    const float4 world = mul(draw.model, float4(v[0], v[1], v[2], 1.0));
    output.position = atlas ? mul(pc.scene->atlasViewProj[pc.viewFlags & 0xffu], world) : mul(pc.scene->cascadeViewProj[pc.viewFlags], world);
    output.uv = float2(v[6], v[7]);
    return output;
}

[shader("fragment")]
void fsShadow(ShadowVsOut input) {
    const DrawGpu draw = pc.draws[pc.drawIndex];
    const MaterialGpu material = pc.materials[draw.material];
    if ((material.info.x & 1u) != 0) {
        const float alpha = material.baseColor.a * textures[NonUniformResourceIndex(material.textures0.x)].SampleLevel(colorSampler, input.uv, 0.0).a;
        if (alpha < float(material.info.y) / 255.0) {
            discard;
        }
    }
}
