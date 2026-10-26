// The GPU records shared by the mesh shaders (lib/mesh_common.slang) and the culling compute shader (cull.slang). They mirror the structs of
// the same name in engine/src/render/renderer.cpp and render/gpu_culling.hpp (sizes asserted there).

struct DrawGpu {
    column_major float4x4 model;         // column-major like GLM; the vertex stage multiplies it with SceneGpu.viewProj (Task 10.2)
    column_major float4x4 previousModel;
    float4 normalMatrix0;      // inverse transpose of the model's 3x3, one column per vector (w unused)
    float4 normalMatrix1;
    float4 normalMatrix2;
    uint material;             // index into the material buffer
    uint flags;                // bit 0: axis colours (test aid), bit 1: view-model (uses SceneGpu.viewModelViewProj)
    uint pickId;               // Task 6.5: DebugView::EntityId
    int lightmap;              // Task 11.9c: bindless slot of the instance's lightmap atlas (-1 = none)
    float4 lightmapScaleOffset; // xy: scale, zw: offset of the model's lightmap UVs inside that lightmap
    float2 *lightmapUv;        // the mesh's uv1 stream (one float2 per vertex), read only when lightmap >= 0
    uint64_t pad;              // keeps the record 224 bytes (a multiple of 16)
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

// Task 11.5: one box decal (176 bytes, mirrored by DecalGpu in engine/src/render/renderer.cpp). The box is the unit cube [-0.5, 0.5]^3 of
// `worldToDecal`; the decal looks down its local -Z onto a surface whose normal is the local +Z.
struct DecalGpu {
    column_major float4x4 worldToDecal;
    float4 axisX;              // xyz: the decal's local axes in world space (unit length): the tangent frame of its normal map
    float4 axisY;
    float4 axisZ;
    float4 sphere;             // xyz: centre in world space, w: radius of the box's bounding sphere (for the cluster lists)
    float4 color;              // rgb: tint (linear), a: opacity
    float4 params;             // x: cos of the largest angle between surface normal and axis, y: fade distance from the camera, z: normal strength
    uint4 info;                // x: index in the material buffer
};

// Task 11.8a (decision 100): one box reflection probe (48 bytes, mirrored by ProbeGpu in engine/src/render/renderer.cpp), stored after the decals.
struct ProbeGpu {
    float4 centerBlend;        // xyz: the capture point and the centre of the box, w: blend distance
    float4 extentsImportance;  // xyz: half size of the box, w: importance
    uint4 info;                // x: the probe's layer group (slot) in the probe cube array
};

// Task 11.10 (decision 106): one box of fog (96 bytes, mirrored by FogVolumeGpu in engine/src/render/renderer.cpp), stored after the probes.
struct FogVolumeGpu {
    column_major float4x4 worldToBox; // the unit cube [-0.5, 0.5]^3 of the entity's transform (with its size as the scale)
    float4 sizeBlend;                 // xyz: box size in metres, w: blend distance in metres
    float4 colorDensity;              // rgb: albedo, a: extinction per metre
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
    // Task 11.1, motion vectors: viewProj and viewModelViewProj carry the sub-pixel jitter (when it is on); these are the same without it, and
    // the previous frame's (unjittered), so a vertex's motion is mul(viewProjNoJitter, world) - mul(previousViewProj, previousWorld)
    column_major float4x4 viewProjNoJitter;
    column_major float4x4 previousViewProj;
    column_major float4x4 viewModelNoJitter;
    column_major float4x4 viewModelPrevious;
    float4 jitter;             // xy: this frame's jitter in NDC (0 without it), zw: unused
    // Task 11.8b, screen-space reflections (decision 102): the lit shader ray marches the depth pyramid (set 2, binding 10) and reads the previous frame's
    // colour (binding 11). ssrInfo.x = 1: it does; y = 1: the history holds the last frame; zw: the size of both images in pixels.
    float4 ssrParams;          // x: most steps, y: thickness in metres, z: intensity, w: noise seed
    float4 ssrDepth;           // linear depth = 1 / (x + y * depth); z: pyramid levels, w: history levels
    uint4 ssrInfo;
    column_major float4x4 ssrReproject; // this frame's jittered clip -> the previous frame's clip (the camera motion)
    // Task 11.4, clustered lights (engine/src/render/light_clusters.hpp): a froxel grid of light lists in the camera's view, found from the world
    // position with viewProjNoJitter. clusterGrid.w = 0: the lit shader loops over all lights as before.
    uint4 clusterGrid;         // xyz: tiles in x and y, slices in depth; w: 1 = the lit shader reads the lists
    float4 clusterParams;      // x: near, y: far (the slice range; the first and last slice reach to 0 and infinity), z: slices / ln(far / near), w: lights per cluster
    uint *clusterCounts;       // per cluster (slice-major, then row, then column): how many lights it lists
    uint *clusterIndices;      // per cluster, clusterParams.w entries: indices into the light array
    // Task 11.5, decals (decision 096): box decals listed per cluster like the lights (same grid, own lists). clusterGrid.w bit 1 (value 2) = the lit
    // shader applies the decals; bit 0 (value 1) = it reads the light lists.
    uint4 decalInfo;           // x: number of decals, y: decals per cluster
    uint *decalCounts;         // per cluster: how many decals it lists
    uint *decalIndices;        // per cluster, decalInfo.y entries: indices into `decals`
    DecalGpu *decals;
    // Task 11.7, GTAO (decision 098): gtaoInfo.x = 1: the lit shader reads the occlusion image (set 2, binding 8) at its own pixel
    uint2 gtaoInfo;
    // Task 11.8a, reflection probes (decision 100): probeInfo.x = number of probes (0 = the lit shader never touches set 2, binding 9)
    uint2 probeInfo;
    ProbeGpu *probes;
    // Task 11.10, volumetric fog (decision 106). The froxel volume (set 2, binding 12; 160 x 90 x 64 as a 2D array) is a function of the world position
    // projected with viewProjNoJitter (xy) and the view depth w (exponential slices between fogRange.x and fogRange.y). fogInfo.x = 1: the lit shader and
    // the sky apply it; fogInfo.y: number of fog volumes; fogInfo.z: lights listed in the clusters (the scatter pass loops over them).
    float4 fogRange;           // x: near, y: far, z: slices / ln(far / near), w: ln(far / near) / slices
    float4 fogParams;          // x: global density, y: height, z: height falloff, w: anisotropy g
    float4 fogColor;           // rgb: albedo of the global fog
    uint4 fogInfo;
    column_major float4x4 fogInverse; // viewProjNoJitter inverted (clip -> world)
    FogVolumeGpu *fogVolumes;
    uint64_t fogPad;
};

// Task 10.3b: what the culling pass knows about one instance slot (64 bytes, written by the CPU when the instance changes)
struct CullSource {
    float4 boundsCenter;       // the mesh's box in object space: centre
    float4 boundsExtent;       // half size
    float *vertices;           // the mesh's vertices (the vertex stage pulls from here when the draw comes from the indirect buffer)
    uint indexCount;
    uint firstIndex;           // counted from the start of the index buffer bound for the bucket
    int vertexOffset;
    uint bucket;               // which indirect list the draw goes to, ~0 = the slot is not culled by the GPU
    uint meshletFirst;         // Task 10.6: the meshlets of the chosen index range (into MeshletTables.meshlets)
    uint meshletCount;
};

// Task 10.6: a cluster of up to 64 vertices and 124 triangles of one index range (48 bytes, mirrored by MeshletGpu in render/meshlets.hpp)
struct MeshletGpu {
    uint vertexOffset;         // first entry in MeshletTables.vertexIndices (absolute vertex indices of the mesh)
    uint triangleOffset;       // first entry in MeshletTables.triangles (one word per triangle: three 8-bit indices into this meshlet's vertices)
    uint vertexCount;
    uint triangleCount;
    float4 sphere;             // object space bounding sphere: xyz centre, w radius
    float4 cone;               // xyz: mean triangle normal, w: sin of the cone's half angle (>= 1: no backface culling)
};

struct MeshletTables {
    MeshletGpu *meshlets;
    uint *vertexIndices;
    uint *triangles;
    uint pad;
};
