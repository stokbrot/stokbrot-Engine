// The sky background (Task 5.7): one full-screen triangle drawn first in the scene pass (no depth test, no depth write), colouring every pixel
// with the environment cube along the camera ray. Meshes drawn after it cover it. Set 2 is the lit shader's (shadows, then the image-based
// lighting maps of Task 5.7): binding 6 is the linear clamp sampler and binding 7 the environment cube.

struct SkyPush {
    column_major float4x4 inverseViewProjection; // clip -> world (the camera's view-projection inverted)
    float4 cameraScale;                           // xyz: camera position, w: intensity * exposure
    float4 fog;                                   // x: 1 = the fog of the froxel volume (set 2, binding 12) is applied (Task 11.10)
};
[[vk::push_constant]] SkyPush pc;

[[vk::binding(6, 2)]] SamplerState environmentSampler;
[[vk::binding(7, 2)]] TextureCube<float4> environmentCube;
[[vk::binding(12, 2)]] Texture2DArray<float4> fogVolume; // partially bound: nothing is behind it while pc.fog.x is 0
#include "lib/gpu_records.slang"
#include "lib/fog_volume.slang"

struct SkyVsOut {
    float4 position : SV_Position;
    float2 ndc : TEXCOORD0;
};

[shader("vertex")]
SkyVsOut vsSky(uint vertexId : SV_VertexID) {
    const float2 uv = float2(float((vertexId << 1) & 2), float(vertexId & 2));
    SkyVsOut output;
    output.ndc = uv * 2.0 - 1.0;
    output.position = float4(output.ndc, 0.0, 1.0);
    return output;
}

[shader("fragment")]
float4 fsSky(SkyVsOut input) : SV_Target {
    // reversed-Z: depth 1 is the near plane
    float4 world = mul(pc.inverseViewProjection, float4(input.ndc, 1.0, 1.0));
    const float3 direction = normalize(world.xyz / world.w - pc.cameraScale.xyz);
    float3 color = environmentCube.SampleLevel(environmentSampler, direction, 0).rgb * pc.cameraScale.w;
    if (pc.fog.x != 0.0) { // the whole length of the volume: the sky is behind all of the fog
        const float4 fog = fogLookup(fogVolume, environmentSampler, input.ndc * 0.5 + 0.5, 64.0);
        color = color * fog.a + fog.rgb;
    }
    return float4(color, 1.0);
}
