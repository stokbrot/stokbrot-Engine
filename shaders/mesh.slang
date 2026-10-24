// The unlit mesh shader: colour = baseColor * texture (render.debug_view=base_color) or the world-space normal (render.debug_view=normals).
// The lit shader is pbr.slang; both share lib/mesh_common.slang (records, push constants, vertex stage). The target is sRGB, so the
// hardware encodes when it writes.

#include "lib/mesh_common.slang"

[shader("fragment")]
float4 fsMain(VsOut input) : SV_Target {
    DrawGpu *draw = &pc.draws[input.drawId];
    MaterialGpu *material = &pc.materials[draw->material];
    const float4 texel = textures[NonUniformResourceIndex(material->textures0.x)].Sample(colorSampler, input.uv);
    if ((material->info.x & 1u) != 0 && material->baseColor.a * texel.a < float(material->info.y) / 255.0) {
        discard;
    }
    if ((pc.viewFlags & 4u) != 0) {
        return float4(0.9, 0.95, 1.0, 1.0); // wireframe view (Task 5.10): the edges of every triangle
    }
    if ((pc.viewFlags & 8u) != 0) {
        // entity id view (Task 6.5): the id's three bytes as colour. The target is sRGB, so the value written is the decoded one and the
        // 8-bit picture holds the id's bytes (Renderer::readLastCapture, the pick reads one pixel)
        const uint3 bytes = uint3(draw->pickId & 255u, (draw->pickId >> 8) & 255u, (draw->pickId >> 16) & 255u);
        const float3 encoded = float3(bytes) / 255.0;
        const float3 low = encoded / 12.92;
        const float3 high = pow((encoded + 0.055) / 1.055, 2.4);
        return float4(select(encoded <= 0.04045, low, high), 1.0);
    }
    if ((pc.viewFlags & 1u) != 0) {
        return float4(normalize(input.worldNormal) * 0.5 + 0.5, 1.0);
    }
    float3 color = material->baseColor.rgb * texel.rgb;
    if ((draw->flags & 1u) != 0) {
        // the face colour of the test cube: the dominant axis of the normal; positive = that primary, negative = its complement
        const float3 n = input.objectNormal;
        const float3 a = abs(n);
        float3 axis = float3(0, 0, 1);
        float sign = n.z;
        if (a.x >= a.y && a.x >= a.z) {
            axis = float3(1, 0, 0);
            sign = n.x;
        } else if (a.y >= a.z) {
            axis = float3(0, 1, 0);
            sign = n.y;
        }
        color *= (sign >= 0.0) ? axis : float3(1, 1, 1) - axis;
    }
    return float4(color, 1.0);
}
