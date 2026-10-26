// Motion vectors from the camera alone (Task 11.1, decision 092): every pixel's depth is taken back to the previous frame's clip space with one
// matrix (previous view-projection times the inverse of this frame's jittered one), so a static world needs nothing but the depth buffer. The
// sky (depth 0, the far plane) moves with the camera's rotation like everything else. The value is in UV units without the jitter:
// uv_previous = uv - velocity. `velocity_objects` (velocity.slang) then overwrites the pixels of the draws that move.
// csShow is the debug view `velocity`: grey (0.5) where nothing moves, red and green grow by 1/16 per pixel of motion in x and y.

struct VelocityPush {
    column_major float4x4 reproject; // this frame's jittered clip -> the previous frame's clip
    float4 jitter;                   // xy: this frame's jitter in NDC
    uint width;
    uint height;
    uint pad0;
    uint pad1;
};
[[vk::push_constant]] VelocityPush pc;

[[vk::binding(0, 0)]] Texture2D<float> depth;
[[vk::binding(1, 0)]] [format("rg16f")] RWTexture2D<float2> velocity;
[[vk::binding(2, 0)]] [format("rgba16f")] RWTexture2D<float4> picture;

[shader("compute")]
[numthreads(8, 8, 1)]
void csCamera(uint3 id : SV_DispatchThreadID) {
    if (id.x >= pc.width || id.y >= pc.height) {
        return;
    }
    const float2 ndc = (float2(id.xy) + 0.5) / float2(pc.width, pc.height) * 2.0 - 1.0;
    const float4 previous = mul(pc.reproject, float4(ndc, depth.Load(int3(id.xy, 0)), 1.0));
    velocity[id.xy] = ((ndc - pc.jitter.xy) - previous.xy / previous.w) * 0.5;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csShow(uint3 id : SV_DispatchThreadID) {
    if (id.x >= pc.width || id.y >= pc.height) {
        return;
    }
    const float2 pixels = velocity[id.xy] * float2(pc.width, pc.height);
    picture[id.xy] = float4(0.5 + pixels / 16.0, 0.5, 1.0);
}
