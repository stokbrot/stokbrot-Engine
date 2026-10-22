// Shaders for the real-GPU tests of the GPU layer (Task 5.4a, engine/src/gpu/gpu_probe.cpp): compute that fills a buffer and an image, a
// cube image written per face and per mip and then sampled through a cube view, a depth-only draw for the depth bias, and a comparison
// sampler read. Not used by the renderer.

struct ProbePush {
    uint4 ints;   // x: layer or face, y: mip, z: size
    float4 floats; // x: value, y: reference depth 0, z: reference depth 1
};
[[vk::push_constant]] ProbePush pc;

[[vk::binding(0, 0)]] RWStructuredBuffer<uint> bufOut;
[[vk::binding(1, 0)]] [format("r32f")] RWTexture2D<float> imgOut;
[[vk::binding(2, 0)]] [format("rgba32f")] RWTexture2DArray<float4> faceArray;
[[vk::binding(3, 0)]] [format("rgba32f")] RWTexture2D<float4> faceSingle;
[[vk::binding(4, 0)]] TextureCube<float4> cubeTex;
[[vk::binding(5, 0)]] SamplerState cubeSampler;
[[vk::binding(6, 0)]] RWStructuredBuffer<float4> cubeOut;
[[vk::binding(7, 0)]] Texture2D<float> depthTex;
[[vk::binding(8, 0)]] SamplerComparisonState depthSampler;
[[vk::binding(9, 0)]] RWStructuredBuffer<float> compareOut;

// out[i] = i * 3 + 1
[shader("compute")]
[numthreads(64, 1, 1)]
void csBuffer(uint3 id : SV_DispatchThreadID) {
    if (id.x < pc.ints.z) {
        bufOut[id.x] = id.x * 3u + 1u;
    }
}

// texel (x, y) = x + 100 y
[shader("compute")]
[numthreads(8, 8, 1)]
void csImage(uint3 id : SV_DispatchThreadID) {
    if (id.x < pc.ints.z && id.y < pc.ints.z) {
        imgOut[id.xy] = float(id.x) + 100.0 * float(id.y);
    }
}

// every texel of the layers of the array view = (value + layer, face + 1, x, y) where the face is the view's layer + pc.ints.x
[shader("compute")]
[numthreads(8, 8, 1)]
void csFaceArray(uint3 id : SV_DispatchThreadID) {
    if (id.x < pc.ints.z && id.y < pc.ints.z) {
        faceArray[uint3(id.xy, id.z)] = float4(pc.floats.x + float(id.z), float(id.z + pc.ints.x + 1u), float(id.x), float(id.y));
    }
}

// the same for a single-layer 2D view of face pc.ints.x
[shader("compute")]
[numthreads(8, 8, 1)]
void csFaceSingle(uint3 id : SV_DispatchThreadID) {
    if (id.x < pc.ints.z && id.y < pc.ints.z) {
        faceSingle[id.xy] = float4(pc.floats.x, float(pc.ints.x + 1u), float(id.x), float(id.y));
    }
}

// samples the six axis directions at mip pc.ints.y: +X -X +Y -Y +Z -Z (the faces in Vulkan's order)
[shader("compute")]
[numthreads(6, 1, 1)]
void csSampleCube(uint3 id : SV_DispatchThreadID) {
    float3 directions[6] = {float3(1, 0, 0), float3(-1, 0, 0), float3(0, 1, 0), float3(0, -1, 0), float3(0, 0, 1), float3(0, 0, -1)};
    cubeOut[id.x] = cubeTex.SampleLevel(cubeSampler, directions[id.x], float(pc.ints.y));
}

struct VsOut {
    float4 position : SV_Position;
};

// one fullscreen triangle at constant depth pc.floats.x
[shader("vertex")]
VsOut vsDepth(uint vertexId : SV_VertexID) {
    float2 uv = float2((vertexId << 1) & 2, vertexId & 2);
    VsOut output;
    output.position = float4(uv * 2.0 - 1.0, pc.floats.x, 1.0);
    return output;
}

[shader("fragment")]
void fsDepth(VsOut input) {}

// compareOut[0], [1] = the comparison sampler's answer for the reference depths pc.floats.y and .z against the centre texel
[shader("compute")]
[numthreads(2, 1, 1)]
void csCompare(uint3 id : SV_DispatchThreadID) {
    float reference = id.x == 0 ? pc.floats.y : pc.floats.z;
    compareOut[id.x] = depthTex.SampleCmpLevelZero(depthSampler, float2(0.5, 0.5), reference);
}
