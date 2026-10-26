// Motion vectors of the draws that move (Task 11.1, decision 092): the pass `velocity_objects` draws every opaque or masked draw whose model
// changed since the last frame, every skinned draw and every view-model draw over the camera motion that `velocity_camera.slang` wrote for the
// whole picture. The position is the lit pass's (transformVertex, jittered), tested against the finished depth buffer with GREATER_OR_EQUAL and
// no depth write, so only the visible surface writes; the motion itself is measured without the jitter. Skinned draws move by their model only
// (the previous pose is not kept). The value is the change of the NDC position halved, i.e. in UV units: uv_previous = uv - velocity.

#include "lib/mesh_common.slang"

struct VelocityVsOut {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
    float4 current : TEXCOORD1;  // clip position this frame without the jitter
    float4 previous : TEXCOORD2; // clip position last frame
    nointerpolation uint drawId : TEXCOORD3;
};

[shader("vertex")]
VelocityVsOut vsVelocity(uint vertexId : SV_VertexID, uint baseVertex : SV_StartVertexLocation) {
    const uint vertexIndex = vertexId + baseVertex;
    const VsOut lit = transformVertex(pc.drawIndex, pc.vertices, vertexIndex);
    DrawGpu *draw = &pc.draws[pc.drawIndex];
    SceneGpu *scene = pc.scene;
    float *v = pc.vertices + vertexIndex * 12;
    const float4 position = float4(v[0], v[1], v[2], 1.0);
    const bool viewModel = (draw->flags & 2u) != 0;
    VelocityVsOut output;
    output.position = lit.position;
    output.uv = lit.uv;
    output.current = mul(viewModel ? scene->viewModelNoJitter : scene->viewProjNoJitter, float4(lit.worldPosition, 1.0));
    output.previous = mul(viewModel ? scene->viewModelPrevious : scene->previousViewProj, mul(draw->previousModel, position));
    output.drawId = pc.drawIndex;
    return output;
}

[shader("fragment")]
float2 fsVelocity(VelocityVsOut input) : SV_Target {
    DrawGpu *draw = &pc.draws[input.drawId];
    MaterialGpu *material = &pc.materials[draw->material];
    const float4 base = material->baseColor * textures[NonUniformResourceIndex(material->textures0.x)].Sample(colorSampler, input.uv);
    if ((material->info.x & 1u) != 0 && base.a < float(material->info.y) / 255.0) {
        discard; // the holes of a masked material keep what is behind them
    }
    return (input.current.xy / input.current.w - input.previous.xy / input.previous.w) * 0.5;
}
