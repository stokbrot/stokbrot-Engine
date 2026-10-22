// The fragment stage of the depth pre-pass (Task 5.3): no colour output, only the alpha-mask discard, so masked materials (foliage) cut the
// same holes in the depth buffer as in the lit pass. The pre-pass pipelines use the vertex stage of pbr.spv (the same code as the lit pass),
// which is what makes the depths of both passes bit-identical for the EQUAL test of the lit pass.
// The texture is sampled in uniform control flow, exactly like pbr.slang does, so the implicit LOD (and with it the alpha at the edges of
// a leaf) is the same in both passes.

#include "lib/mesh_common.slang"

[shader("fragment")]
void fsMain(VsOut input) {
    const DrawGpu draw = pc.draws[pc.drawIndex];
    const MaterialGpu material = pc.materials[draw.material];
    const float4 base = material.baseColor * textures[NonUniformResourceIndex(material.textures0.x)].Sample(colorSampler, input.uv);
    if ((material.info.x & 1u) != 0 && base.a < float(material.info.y) / 255.0) {
        discard;
    }
}
