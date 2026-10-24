// What the mesh shaders (mesh.slang: unlit, pbr.slang: lit) share: the GPU records, the push constants, the bindless texture table and
// the vertex stage. Vertex pulling (Task 2.7, engine vertex since Task 3.3b): there is no vertex input state. The vertex shader reads the
// mesh's vertices straight from the buffer whose GPU address arrives in a push constant; the index buffer still drives the vertex id (the
// index value, SV_VertexID, plus the draw's vertexOffset, SV_StartVertexLocation). Each vertex is 12 floats (position xyz, normal xyz, uv,
// tangent xyzw), matching stok::MeshVertex / ModelVertex. Set 0 / set 1 are the bindless texture array and the sampler of the quad
// pipeline (the layout is shared).
//
// Task 5.1: the per-draw data (matrices, material index, flags) and the materials are two storage buffers read through their GPU
// addresses. Task 5.2 adds the scene record (camera, exposure, ambient) and the light array. DrawGpu, MaterialGpu, LightGpu and SceneGpu
// mirror the structs of the same name in engine/src/render/renderer.cpp (sizes asserted there).

struct DrawGpu {
    column_major float4x4 model;         // column-major like GLM; the vertex stage multiplies it with SceneGpu.viewProj (Task 10.2)
    column_major float4x4 previousModel;
    float4 normalMatrix0;      // inverse transpose of the model's 3x3, one column per vector (w unused)
    float4 normalMatrix1;
    float4 normalMatrix2;
    uint material;             // index into the material buffer
    uint flags;                // bit 0: axis colours (test aid), bit 1: view-model (uses SceneGpu.viewModelViewProj)
    uint pickId;               // Task 6.5: DebugView::EntityId
    uint pad1;
};

struct MaterialGpu {
    float4 baseColor;
    float4 emissive;           // xyz: emissive factor
    float4 surface;            // x: metallic, y: roughness
    uint4 info;                // x: flags (bit 0: alpha mask, bit 1: blend, bit 2: double sided), y: alpha cutoff in 1/255 steps
    uint4 textures0;           // slots in the bindless table: base colour, normal, metallic-roughness, occlusion
    uint4 textures1;           // x: emissive
};

static const uint LIGHT_DIRECTIONAL = 0;
static const uint LIGHT_POINT = 1;
static const uint LIGHT_SPOT = 2;

struct LightGpu {
    float4 positionRange;      // xyz: world position (point, spot), w: range in metres (0 = no cut-off)
    float4 direction;          // xyz: the way the light travels (directional, spot)
    float4 radiance;           // xyz: colour * intensity: lux for a directional light, candela for point and spot
    float4 spot;               // x: angle scale, y: angle offset (glTF KHR_lights_punctual)
    uint4 info;                // x: LIGHT_*, y: 1 = shadowed by the cascades of the scene record (Task 5.5), 2 = by tiles of the shadow atlas (Task 5.6),
                               // z: first atlas tile, w: number of atlas tiles (1 spot, 6 point)
};

struct SceneGpu {
    float4 cameraExposure;     // xyz: camera position in world space, w: exposure (linear multiplier applied to the lit colour)
    float4 ambient;            // xyz: constant ambient radiance (used while iblParams.y is 0)
    uint4 counts;              // x: number of lights
    // Task 5.5, cascaded shadow maps of the shadowed directional light (engine/include/stok/render/shadow_cascades.hpp)
    float4 cameraForward;      // xyz: the camera's forward axis, w: where the shadows end (camera depth in metres, 0 = no shadows)
    float4 shadowParams;       // x: normal offset in texels, y: depth bias in metres, z: PCF radius in taps, w: 1 / map size
    float4 cascadeSplits;      // camera depth where cascade i ends
    float4 cascadeTexel;       // world size of one texel of cascade i
    float4 cascadeDepthRange;  // metres between depth 0 and depth 1 of cascade i
    column_major float4x4 cascadeViewProj[4]; // world -> shadow clip
    // Task 5.6, the shadow atlas of spot and point lights (engine/include/stok/render/shadow_atlas.hpp)
    float4 atlasParams;        // x: tiles per row, y: 1 / tiles per row, z: 1 / atlas size in texels, w: tile size in texels
    // Task 5.7, image-based lighting (engine/src/render/environment.hpp)
    float4 iblParams;          // x: intensity, y: 1 = light from the environment maps (0: the constant ambient above), z: last specular mip
    column_major float4x4 atlasViewProj[32]; // per tile: world -> shadow clip; tile i sits at cell (i % tilesPerRow, i / tilesPerRow)
    column_major float4x4 viewProj;          // Task 10.2: the camera's viewProjection (world -> clip), written for every view
    column_major float4x4 viewModelViewProj; // the view-model's own (draws with flag bit 1)
};

struct PushConstants {
    DrawGpu *draws;
    MaterialGpu *materials;
    float *vertices;           // GPU address of the vertex buffer
    SceneGpu *scene;
    LightGpu *lights;
    Atomic<uint> *overdraw;    // Task 5.3: counter of lit fragment invocations (written when viewFlags bit 1 is set)
    uint drawIndex;
    uint viewFlags;            // bit 0: normals view, bit 1: count the lit fragments, bit 2: wireframe colour, bits 4..7: lit debug view (pbr.slang)
};
[[vk::push_constant]] PushConstants pc;

[[vk::binding(0, 0)]] Texture2D<float4> textures[];
[[vk::binding(0, 1)]] SamplerState colorSampler;

struct VsOut {
    float4 position : SV_Position;
    float3 objectNormal : TEXCOORD0;
    float3 worldNormal : TEXCOORD1;
    float2 uv : TEXCOORD2;
    float4 worldTangent : TEXCOORD3; // xyz: tangent in world space, w: bitangent sign
    float3 worldPosition : TEXCOORD4;
};

[shader("vertex")]
VsOut vsMain(uint vertexId : SV_VertexID, uint baseVertex : SV_StartVertexLocation) {
    DrawGpu *draw = &pc.draws[pc.drawIndex];
    // Slang gives SV_VertexID the D3D meaning (the index without the draw's vertexOffset); vertex pulling needs both.
    float *v = pc.vertices + (vertexId + baseVertex) * 12;
    const float3 normal = float3(v[3], v[4], v[5]);
    const float4 position = float4(v[0], v[1], v[2], 1.0);
    VsOut output;
    const float4 world = mul(draw->model, position);
    SceneGpu *scene = pc.scene;
    output.position = (draw->flags & 2u) != 0 ? mul(scene->viewModelViewProj, world) : mul(scene->viewProj, world);
    output.objectNormal = normal;
    output.worldNormal = float3(draw->normalMatrix0.x * normal.x + draw->normalMatrix1.x * normal.y + draw->normalMatrix2.x * normal.z,
                                draw->normalMatrix0.y * normal.x + draw->normalMatrix1.y * normal.y + draw->normalMatrix2.y * normal.z,
                                draw->normalMatrix0.z * normal.x + draw->normalMatrix1.z * normal.y + draw->normalMatrix2.z * normal.z);
    output.uv = float2(v[6], v[7]);
    output.worldTangent = float4(mul(draw->model, float4(v[8], v[9], v[10], 0.0)).xyz, v[11]);
    output.worldPosition = world.xyz;
    return output;
}
