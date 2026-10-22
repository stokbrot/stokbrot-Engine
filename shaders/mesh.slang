// The unlit mesh shader: colour = baseColor * texture (render.debug_view=base_color) or the world-space normal (render.debug_view=normals).
// The lit shader is pbr.slang; both share lib/mesh_common.slang (records, push constants, vertex stage). The target is sRGB, so the
// hardware encodes when it writes.

#include "lib/mesh_common.slang"

[shader("fragment")]
float4 fsMain(VsOut input) : SV_Target {
    const DrawGpu draw = pc.draws[pc.drawIndex];
    const MaterialGpu material = pc.materials[draw.material];
    const float4 texel = textures[NonUniformResourceIndex(material.textures0.x)].Sample(colorSampler, input.uv);
    if ((material.info.x & 1u) != 0 && material.baseColor.a * texel.a < float(material.info.y) / 255.0) {
        discard;
    }
    if ((pc.viewFlags & 4u) != 0) {
        return float4(0.9, 0.95, 1.0, 1.0); // wireframe view (Task 5.10): the edges of every triangle
    }
    if ((pc.viewFlags & 1u) != 0) {
        return float4(normalize(input.worldNormal) * 0.5 + 0.5, 1.0);
    }
    float3 color = material.baseColor.rgb * texel.rgb;
    if ((draw.flags & 1u) != 0) {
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
