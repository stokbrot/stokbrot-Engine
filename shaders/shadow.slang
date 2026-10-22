// The shadow pass (Task 5.5): the casters drawn depth-only into one layer of the cascade array. The vertex stage projects with the cascade matrix
// of the scene record (the cascade index arrives in the push constant viewFlags); the fragment stage only cuts the holes of alpha-masked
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
    output.position = mul(pc.scene->cascadeViewProj[pc.viewFlags], mul(draw.model, float4(v[0], v[1], v[2], 1.0)));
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
