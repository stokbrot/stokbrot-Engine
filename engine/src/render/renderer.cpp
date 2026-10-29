// The renderer facade (Task 2.4): one offscreen sRGB colour target, cleared every frame, optionally
// copied to a readback buffer. Records Vulkan 1.3 commands (synchronization2, dynamic rendering)
// into the open frame of the GpuDevice.
#include "stok/render/renderer.hpp"

#include "gpu/gpu_device_impl.hpp"
#include "render/environment.hpp"
#include "render/fog.hpp"
#include "render/fsr.hpp"
#include "render/geometry_arena.hpp"
#include "render/gpu_culling.hpp"
#include "render/camera_fx.hpp"
#include "render/gtao.hpp"
#include "render/hiz.hpp"
#include "render/light_clusters.hpp"
#include "render/meshlets.hpp"
#include "render/motion_vectors.hpp"
#include "render/particles.hpp"
#include "render/post.hpp"
#include "render/reflection_probes.hpp"
#include "render/skinning.hpp"
#include "render/ssr.hpp"
#include "render/taa.hpp"
#include "stok/core/assert.hpp"
#include "stok/core/cvar.hpp"
#include "stok/core/frame_stats.hpp"
#include "stok/core/handle.hpp"
#include "stok/core/log.hpp"
#include "stok/core/memory.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/vfs.hpp"
#include "stok/render/camera.hpp"
#include "stok/render/quality.hpp"
#include "stok/render/render_graph.hpp"
#include "stok/render/shadow_atlas.hpp"
#include "stok/render/shadow_cascades.hpp"
#include "stok/render/test_scene.hpp"
#include "stok/render/ui_input.hpp"
#include "stok/render/ui_layer.hpp"
#include "stok/render/ui_theme.hpp"

#include <glm/gtc/matrix_inverse.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <imgui.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <format>
#include <limits>
#include <sstream>

STOK_DEFINE_LOG_CATEGORY(Render, "render")
STOK_DECLARE_LOG_CATEGORY(ProbesLog)

namespace stok {

// A mesh in video memory: vertices are pulled by address, indices come from a real index buffer.
struct MeshEntry {
    GeometryArena::Allocation
        geometry; // Task 10.2: the vertices, then the indices, in one block of the mesh arena
    float boundsMin[3] = {0, 0, 0}; // Task 10.3: the box around all vertices, object space
    float boundsMax[3] = {0, 0, 0};
    uint32_t indexBase = 0; // the first index, counted in indices from the start of the arena chunk
                            // (added to every draw's firstIndex)
    uint64_t vertexAddress = 0;
    uint32_t indexCount = 0;
    uint32_t vertexCount = 0;
    uint64_t meshletId = 0;           // Task 10.6: names the mesh in the MeshletStore
    std::vector<uint32_t> cpuIndices; // Task 10.6: kept (with the positions) when the device has
                                      // mesh shaders, to build the meshlets of a range later
    std::vector<float> cpuPositions;  //   three floats per vertex
    GpuBufferHandle skin;             // Task 7.8c: the skin stream (null for a static mesh)
    uint64_t skinAddress = 0;
    uint32_t skinJoints = 0; // the palette size a draw of this mesh needs (highest joint index + 1)
    GpuBufferHandle uv1; // Task 11.9c: the lightmap UVs, one float2 per vertex (null when the mesh
                         // was made without them)
    uint64_t uv1Address = 0;
    std::string name;
};

// A texture in video memory and its slot in the bindless texture array (set 0, binding 0 of the
// quad pipeline).
struct TextureEntry {
    GpuImageHandle image;
    VkImageView view = VK_NULL_HANDLE;
    uint32_t slot = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t mipLevels = 0;
    bool srgb = false; // Task 6.6: the UI shows it through uiTextureId, which has to encode what
                       // the sampler decoded
    std::string name;
};

constexpr uint32_t MAX_TEXTURES = 256; // textures callers can hold; the table has FALLBACK_TEXTURES
                                       // more slots for the renderer's own
constexpr uint32_t FALLBACK_TEXTURES =
    2; // 1x1 white (base colour, metallic-roughness, occlusion, emissive) and flat normal
constexpr int SAMPLER_KIND_COUNT = static_cast<int>(SamplerKind::Count_);

// Task 5.1: one material in the GPU material buffer (96 bytes), mirrored by MaterialGpu in
// shaders/mesh.slang. Texture fields are slots of the bindless table; a material without a texture
// holds the slot of a fallback, so the shader never branches on "has a texture".
struct MaterialGpu {
    float baseColor[4];
    float emissive[4];     // xyz
    float surface[4];      // x: metallic, y: roughness
    uint32_t info[4];      // x: MATERIAL_FLAG_*, y: alpha cutoff in 1/255 steps
    uint32_t textures0[4]; // base colour, normal, metallic-roughness, occlusion
    uint32_t textures1[4]; // x: emissive
};
static_assert(sizeof(MaterialGpu) == 96);
constexpr uint32_t MATERIAL_FLAG_ALPHA_MASK = 1u << 0;
constexpr uint32_t MATERIAL_FLAG_BLEND = 1u << 1;
constexpr uint32_t MATERIAL_FLAG_DOUBLE_SIDED = 1u << 2;

// Task 5.10: the views that keep the unlit mesh shader; every other one runs the lit shader (and
// the shadow passes)
static bool unlitDebugView(DebugView view) {
    return view == DebugView::Normals || view == DebugView::BaseColor ||
           view == DebugView::Wireframe || view == DebugView::EntityId;
}
// The views of the lit shader that show a raw value: no exposure, no post chain, no sky behind
static bool rawDebugView(DebugView view) {
    return view != DebugView::None && view != DebugView::ShadowAtlas &&
           view != DebugView::RenderScale && !unlitDebugView(view);
}
// Task 11.3: the internal size for an output size and a render scale (1 = the output size)
static uint32_t scaledSize(uint32_t output, float scale) {
    return scale >= 0.999f
               ? output
               : std::max(1u,
                          static_cast<uint32_t>(std::lround(static_cast<double>(output) * scale)));
}
// Bits 4..7 of the push constant viewFlags: the mode of the lit shader's debug view (pbr.slang
// DEBUG_*)
static uint32_t litDebugMode(DebugView view) {
    switch (view) {
    case DebugView::Roughness:
        return 1;
    case DebugView::Metallic:
        return 2;
    case DebugView::Ao:
        return 3;
    case DebugView::Emissive:
        return 4;
    case DebugView::Cascades:
        return 5;
    case DebugView::LightCount:
        return 6;
    case DebugView::LightingOnly:
        return 7;
    case DebugView::IblOnly:
        return 8;
    case DebugView::Depth:
        return 9;
    case DebugView::Overdraw:
        return 10;
    case DebugView::Clusters:
        return 11;
    case DebugView::Decals:
        return 12;
    case DebugView::Gtao:
        return 13;
    case DebugView::Reflections:
        return 14;
    case DebugView::Ssr:
        return 15;
    default:
        return 0; // (Lightmap and Fog are bits 11 and 12 of the flags, litDebugFlags: the mode
                  // field only has 4 bits)
    }
}
// Bit 11 of viewFlags: the Lightmap debug view
constexpr uint32_t MESH_VIEW_FLAG_LIGHTMAP_DEBUG = 1u << 11;
// Bit 12: the Fog debug view (Task 11.10)
constexpr uint32_t MESH_VIEW_FLAG_FOG_DEBUG = 1u << 12;
static uint32_t litDebugFlags(DebugView view) {
    return (litDebugMode(view) << 4) |
           (view == DebugView::Lightmap ? MESH_VIEW_FLAG_LIGHTMAP_DEBUG : 0u) |
           (view == DebugView::Fog ? MESH_VIEW_FLAG_FOG_DEBUG : 0u);
}

// One instance in the draw buffer (224 bytes; 192 before Task 11.9a, 208 before 11.9c), mirrored by
// DrawGpu in shaders/lib/mesh_common.slang. The matrices are column-major like GLM; the normal
// matrix is the three columns of the model's inverse-transpose 3x3, each padded to a vec4.
// Task 10.2: the record holds nothing that depends on the camera (the vertex shader multiplies the
// model with SceneGpu::viewProjection), so a static instance's record never changes.
struct DrawGpu {
    float model[16];
    float previousModel[16];
    float normalMatrix[12];
    uint32_t material; // index into the material buffer
    uint32_t flags;    // DRAW_GPU_FLAG_*
    uint32_t pickId;   // Task 6.5: DebugView::EntityId
    int32_t lightmap; // Task 11.9a/c: the bindless slot of the draw's lightmap atlas (-1 = none: no
                      // lightmap, the cvar is off, the mesh has no lightmap UVs or the atlas is not
                      // there)
    float lightmapScaleOffset[4]; // MeshDraw::lightmapScaleOffset
    uint64_t lightmapUv; // GPU address of the mesh's uv1 stream (MeshEntry::uv1Address), 0 = none;
                         // read only when lightmap >= 0
    uint64_t pad; // keeps the size a multiple of 16 whatever the shader compiler's struct alignment
};
static_assert(sizeof(DrawGpu) == 224);
constexpr uint32_t DRAW_GPU_FLAG_AXIS_COLORS = 1u << 0;
constexpr uint32_t DRAW_GPU_FLAG_VIEW_MODEL =
    1u << 1; // the vertex shader uses SceneGpu::viewModelViewProjection

// Task 5.2: one light in the light buffer (80 bytes), mirrored by LightGpu in
// shaders/lib/mesh_common.slang.
struct LightGpu {
    float positionRange[4]; // xyz position, w range
    float direction[4];
    float radiance[4]; // colour * intensity
    float spot[4];     // x: angle scale, y: angle offset
    uint32_t info[4];  // x: LIGHT_GPU_*, y: 1 = shadowed by the cascades, 2 = by atlas tiles; z:
                       // first tile, w: tile count
};
static_assert(sizeof(LightGpu) == 80);
constexpr uint32_t LIGHT_GPU_DIRECTIONAL = 0;
constexpr uint32_t LIGHT_GPU_POINT = 1;
constexpr uint32_t LIGHT_GPU_SPOT = 2;

// Task 11.5: one box decal (176 bytes), mirrored by DecalGpu in shaders/lib/gpu_records.slang.
// Stored after the lights in the scene buffer.
struct DecalGpu {
    float worldToDecal[16];
    float axisX[4];
    float axisY[4];
    float axisZ[4];
    float sphere[4];  // xyz centre, w radius (cluster lists)
    float color[4];   // rgb tint, a opacity
    float params[4];  // x: cos of the largest angle, y: fade distance, z: normal strength
    uint32_t info[4]; // x: material index
};
static_assert(sizeof(DecalGpu) == 176);

// Task 11.8a: one reflection probe (48 bytes), mirrored by ProbeGpu in
// shaders/lib/gpu_records.slang. Stored after the decals in the scene buffer.
struct ProbeGpu {
    float centerBlend[4];       // xyz capture point and box centre, w blend distance
    float extentsImportance[4]; // xyz half extents, w importance
    uint32_t info[4];           // x: slot in the probe cube array
};
static_assert(sizeof(ProbeGpu) == 48);

// Task 11.10: one fog volume (96 bytes), mirrored by FogVolumeGpu in shaders/lib/gpu_records.slang.
// Stored after the probes in the scene buffer.
struct FogVolumeGpu {
    float worldToBox[16];
    float sizeBlend[4];    // xyz size of the box in metres, w blend distance
    float colorDensity[4]; // rgb albedo, a density (1 / m)
};
static_assert(sizeof(FogVolumeGpu) == 96);

// The head of the per-frame scene buffer, followed by the lights: SceneGpu in
// shaders/lib/mesh_common.slang.
struct SceneGpu {
    float cameraExposure[4]; // xyz camera position, w exposure
    float ambient[4];
    uint32_t counts[4];     // x: lights
    float cameraForward[4]; // xyz forward axis, w: end of the shadows (camera depth, 0 = none)
    float
        shadowParams[4]; // x normal offset (texels), y depth bias (m), z PCF radius, w 1 / map size
    float cascadeSplits[4];
    float cascadeTexel[4];
    float cascadeDepthRange[4];
    float cascadeViewProjection[MAX_SHADOW_CASCADES][16];
    float atlasParams[4]; // x tiles per row, y 1 / tiles per row, z 1 / atlas size, w tile size
                          // (Task 5.6)
    float iblParams[4];   // x intensity, y 1 = light from the environment maps, z last specular mip
                          // (Task 5.7)
    float atlasViewProjection[MAX_ATLAS_TILES][16];
    float viewProjection[16]; // Task 10.2: the camera's, for the vertex stage of every mesh pass
    float viewModelViewProjection[16]; // the view-model's own (draws with DRAW_GPU_FLAG_VIEW_MODEL)
    // Task 11.1: the two above carry the sub-pixel jitter when it is on; the same without it and
    // the previous frame's (motion vectors)
    float viewProjectionNoJitter[16];
    float previousViewProjection[16];
    float viewModelNoJitter[16];
    float viewModelPrevious[16];
    float jitter[4]; // xy: this frame's jitter in NDC
    // Task 11.8b: screen-space reflections (see SceneGpu in shaders/lib/gpu_records.slang)
    float ssrParams[4];  // x: most steps, y: thickness in metres, z: intensity, w: noise seed
    float ssrDepth[4];   // linear depth = 1 / (x + y * depth); z: pyramid levels, w: history levels
    uint32_t ssrInfo[4]; // x: 1 = the lit shader traces, y: 1 = the history holds the last frame,
                         // zw: the images' size
    float ssrReproject[16]; // this frame's jittered clip -> the previous frame's clip
    // Task 11.4: the cluster grid of the clustered lights (see SceneGpu in
    // shaders/lib/gpu_records.slang)
    uint32_t clusterGrid[4]; // xyz: tiles x, y and slices; w: 1 = the lit shader reads the lists
    float clusterParams[4];  // x near, y far, z slices / ln(far / near), w lights per cluster
    uint64_t clusterCounts;
    uint64_t clusterIndices;
    // Task 11.5: the decals (DecalGpu below, stored after the lights); clusterGrid[3] bit 1 = the
    // lit shader applies them
    uint32_t decalInfo[4]; // x: number of decals, y: decals per cluster
    uint64_t decalCounts;
    uint64_t decalIndices;
    uint64_t decals;
    uint32_t
        gtaoInfo[2]; // Task 11.7: x = 1: the lit shader reads the GTAO image (set 2, binding 8)
    uint32_t probeInfo[2]; // Task 11.8a: x: number of reflection probes (ProbeGpu, stored after the
                           // decals; the cube array is set 2, binding 9)
    uint64_t probes;
    // Task 11.10: volumetric fog (see SceneGpu in shaders/lib/gpu_records.slang); the fog volumes
    // (FogVolumeGpu) are stored after the probes
    float fogRange[4];    // x near, y far, z slices / ln(far / near), w ln(far / near) / slices
    float fogParams[4];   // x density, y height, z height falloff, w anisotropy
    float fogColor[4];    // rgb albedo
    uint32_t fogInfo[4];  // x: 1 = the lit shader and the sky apply the volume (set 2, binding 12),
                          // y: number of fog volumes, z: lights in the clusters
    float fogInverse[16]; // viewProjectionNoJitter inverted
    uint64_t fogVolumes;
    uint64_t fogPad;
};
static_assert(sizeof(SceneGpu) == 3 * 16 + 5 * 16 + 4 * 64 + 16 + 16 + 32 * 64 + 2 * 64 + 4 * 64 +
                                      16 + 16 + 16 + 16 + 16 + 24 + 8 + 16 + 16 + 16 + 16 + 64 +
                                      4 * 16 + 64 + 16);
static_assert(MAX_ATLAS_TILES == 32);

struct MaterialEntry {
    MaterialDesc desc;
    uint32_t index = 0; // position in the material buffer
    std::string name;
};

// What a mesh draw needs once it passed validation: collected before the scene pass so the draw
// buffer can be filled first.
struct PreparedDraw {
    const MeshEntry *mesh = nullptr;
    VkBuffer indexBuffer = VK_NULL_HANDLE;
    uint32_t indexCount = 0;
    uint32_t firstIndex = 0;
    int32_t vertexOffset = 0;
    uint32_t recordIndex = 0; // the instance's record in the draw buffer (push constant drawIndex)
    uint64_t vertexAddress =
        0; // the mesh's vertices, or (skinned draw) its deformed copy for this frame
    int64_t skinFirstVertex = -1; // skinned draw: where its deformed copy starts in the skinned
                                  // vertex buffer (vertexAddress follows in prepareDraws)
    VkPipeline pipeline = VK_NULL_HANDLE;      // chosen from the view (lit or unlit), the material
                                               // (blend, double sided), the pre-pass
    VkPipeline depthPipeline = VK_NULL_HANDLE; // the pre-pass pipeline of an opaque or masked draw
                                               // (null when there is no pre-pass or for blend)
    bool doubleSided = false;                  // Task 11.1: for the velocity pipeline
    bool moving = false; // Task 11.1: an opaque or masked draw with motion of its own (model
                         // changed, skinned, view-model)
    bool viewModel = false;
};

// What shaders/ui.slang reads from the push constants (32 bytes).
struct UiPushConstants {
    float scale[2];
    float translate[2];
    uint64_t vertices;
    uint32_t textureIndex;
    uint32_t srgbTexture; // 1: the texture is sRGB, so the fragment stage encodes it again (the UI
                          // target holds gamma-encoded colours)
};
static_assert(sizeof(UiPushConstants) == 32);
static_assert(sizeof(ImDrawIdx) == 2, "the UI index buffer is bound as 16-bit");
static_assert(sizeof(ImDrawVert) == 20, "shaders/ui.slang reads 5 words per vertex");

struct Renderer::Impl {
    GpuDevice *device = nullptr;
    Renderer *owner = nullptr; // the Renderer this is the Impl of
    uint32_t width = 0;
    uint32_t height = 0;
    GpuImageHandle target;
    GpuBufferHandle readback;
    VkImage image = VK_NULL_HANDLE;
    // Scene target (Task 2.11): everything is drawn in linear light into this RGBA16F image (values
    // above 1.0 survive), then a blit clamps and sRGB-encodes it into `target`. Same size as the
    // target.
    GpuImageHandle hdr;
    GpuBufferHandle hdrReadback;
    VkImage hdrImage = VK_NULL_HANDLE;
    VkImageView hdrView = VK_NULL_HANDLE;
    VkBuffer hdrReadbackBuffer = VK_NULL_HANDLE;
    GpuImageHandle depth; // reversed-Z depth buffer, always the size of the target (Task 2.8)
    VkImage depthImage = VK_NULL_HANDLE;
    VkImageView depthView = VK_NULL_HANDLE;
    VkBuffer readbackBuffer = VK_NULL_HANDLE;
    int64_t frames = 0;
    int64_t captures = 0;
    int64_t resizes = 0;
    bool captureRecorded = false; // some frame copied the target to the readback buffer
    int64_t drawCalls = 0;
    Vfs *vfs = nullptr;
    VkPipelineLayout emptyLayout = VK_NULL_HANDLE; // no descriptors or push constants yet
    VkPipeline trianglePipeline = VK_NULL_HANDLE;
    VkPipeline meshPipeline = VK_NULL_HANDLE;
    VkPipeline meshPipelineDoubleSided = VK_NULL_HANDLE; // same shader, no face culling
    VkPipeline meshWireframePipeline =
        VK_NULL_HANDLE; // Task 5.10: triangle edges (polygon mode LINE, no face culling)
    // Task 5.2: the lit shader (shaders/pbr.slang), one pipeline per material kind known up front:
    // [blend][double sided]. Blend does not write depth.
    VkPipeline litPipelines[2][2] = {};
    // Task 5.3: the depth pre-pass ([double sided]; vertex stage of pbr.spv, fragment stage of
    // depth.spv, depth write, no colour) and the lit opaque pipelines for the pass after it (depth
    // test EQUAL, no depth write).
    VkPipeline depthPipelines[2] = {};
    VkPipeline meshletDepthPipelines[2] =
        {}; // Task 10.6: the same two passes through the task and mesh stages (meshlet.slang)
    VkPipeline meshletEqualPipelines[2] = {};
    VkPipeline litEqualPipelines[2] = {};
    bool prepassThisFrame =
        false; // the last prepared frame draws opaque meshes twice (pre-pass, then lit)
    bool countingThisFrame =
        false; // the lit shader counts its fragments into this slot's overdraw buffer
    int64_t overdrawFragments =
        0;                    // the last counter value read back (see RenderView::countOverdraw)
    int64_t prepassDraws = 0; // mesh draws recorded into the depth pre-pass so far
    int64_t lightsShaded = 0; // lights shaded so far (one per light per frame with a lit mesh pass)
    int64_t lightsDropped = 0; // lights over MAX_SHADED_LIGHTS
    int64_t drawsOpaque = 0;   // the last frame's mesh draws by kind
    int64_t drawsBlend = 0;
    int64_t drawsVisible =
        0; // Task 10.3: the last frame's colour-pass draws recorded / skipped by frustum culling
    int64_t drawsCulled = 0;
    int64_t instancesTotal = 0; // Task 10.2: the last frame's records in the draw buffer
    int64_t instancesUpdated =
        0; // ... of which were written (all of them with render.gpu_scene off)
    int64_t instancesUploadedBytes = 0; // ... and the bytes of those
    size_t viewModelBase = 0; // Task 5.9: prepared[viewModelBase..] are the view-model draws (drawn
                              // last, in a squeezed depth range)
    float viewModelDepthRange = 0.01f;
    int64_t viewModelDraws = 0; // the last frame's view-model draws
    size_t loadedCacheBytes = 0;
    HandlePool<MeshEntry, MeshTag> meshes{MemoryTag::Render};
    int64_t trianglesDrawn = 0;
    int64_t lodTriangles =
        0; // Task 10.5: triangles of the colour draws at the chosen levels (before culling)
    int64_t lodTriangles0 = 0; //   and at level 0
    int64_t lodReduced = 0;    // draws not at level 0
    uint32_t maxAnisotropy = 16;
    // Textured quads (Task 2.9): set 0 = one sampled image per texture, set 1 = one sampler per
    // SamplerKind
    HandlePool<TextureEntry, TextureTag> textures{MemoryTag::Render};
    VkDescriptorSetLayout textureSetLayout = VK_NULL_HANDLE;
    VkDescriptorSetLayout samplerSetLayout = VK_NULL_HANDLE;
    VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
    VkSampler samplers[SAMPLER_KIND_COUNT] = {};
    VkDescriptorSet samplerSets[SAMPLER_KIND_COUNT] = {};
    // Bindless (Task 2.10): one set holds every texture, shaders pick one by the index in the push
    // constants. A destroyed texture's slot is reused only after the frames in flight that may
    // still read it are done.
    VkDescriptorSet textureSet = VK_NULL_HANDLE;
    std::vector<uint32_t> freeSlots;
    std::vector<std::pair<uint32_t, int64_t>>
        retiredSlots; // slot, value of `frames` when it was retired
    uint32_t nextSlot = 0;
    uint32_t takeSlot();
    VkPipelineLayout quadLayout = VK_NULL_HANDLE;
    VkPipeline quadPipeline = VK_NULL_HANDLE;
    int64_t quadsDrawn = 0;
    // Debug lines (Task 7.2): one line-list pipeline per depth mode, one mapped vertex buffer per
    // frame slot (tested lines first, then overlay)
    VkPipeline debugLinePipelines[2] = {VK_NULL_HANDLE,
                                        VK_NULL_HANDLE}; // [0] depth tested, [1] always on top
    struct DebugLineBuffer {
        GpuBufferHandle vertices;
        uint64_t capacity = 0;
    };
    DebugLineBuffer debugLineBuffers[GpuDevice::FRAMES_IN_FLIGHT];
    int64_t debugLinesDrawn = 0;
    int64_t debugLineBytes = 0;
    bool createDebugLinePipelines(std::string *error);
    uint64_t uploadDebugLines(
        const RenderView &view); // GPU address of the first vertex (0: nothing to draw)
    int64_t lightsSubmitted =
        0; // lights in the render lists so far (stored, not shaded before Phase 5)

    // Materials and per-draw data (Task 5.1). `materialRecords` is the CPU copy of the material
    // buffer, indexed like MaterialEntry::index
    // ([0] is the built-in default material, used by draws without a material). Every frame slot
    // has its own GPU copy and its own draw buffer, so changing a material while earlier frames are
    // in flight is safe, and an index can be reused at once.
    HandlePool<MaterialEntry, MaterialTag> materials{MemoryTag::Render};
    std::vector<MaterialGpu> materialRecords;
    std::vector<uint32_t> freeMaterialIndices;
    uint64_t materialVersion = 1; // bumped by every create/update/destroy; a frame slot's copy is
                                  // current when it has seen this version
    TextureHandle fallbackWhite;
    TextureHandle fallbackNormal;
    struct FrameData {
        GpuBufferHandle materialBuffer;
        GpuBufferHandle drawBuffer;
        GpuBufferHandle sceneBuffer;    // Task 5.2: SceneGpu, then the lights
        GpuBufferHandle overdrawBuffer; // Task 5.3: one uint, the lit fragment counter of the frame
                                        // in this slot (made when counting)
        uint64_t overdrawAddress = 0;
        bool overdrawPending = false;  // the last frame in this slot counted: read the value when
                                       // the slot is next prepared
        uint64_t materialCapacity = 0; // bytes
        uint64_t drawCapacity = 0;
        uint64_t sceneCapacity = 0;
        uint64_t materialVersionSeen = 0;
        uint64_t materialAddress = 0;
        uint64_t drawAddress = 0;
        uint64_t sceneAddress = 0;
        // Task 10.2 (render.gpu_scene): what this slot's draw buffer holds, per instance slot, to
        // upload only the records that changed
        std::vector<DrawGpu> instanceMirror;
        std::vector<uint8_t> instanceValid;
    };
    FrameData frameData[GpuDevice::FRAMES_IN_FLIGHT];
    std::vector<PreparedDraw>
        prepared; // this frame's mesh draws, in draw buffer order (reused every frame)
    bool createFallbacks(std::string *error);
    bool packMaterial(const MaterialDesc &desc, MaterialGpu *out, std::string *why);
    void prepareDraws(const RenderView &view);
    void destroyFrameData();
    int64_t userTextureCount() const;

    // Dear ImGui overlay (Task 2.12b): drawn into the 8-bit target after the blit, through a UNORM
    // view because ImGui colours are already gamma-encoded. Vertex and index data live in one pair
    // of upload buffers per frame slot.
    bool uiEnabled = false;
    ImGuiContext *imgui = nullptr;
    VkImageView uiView = VK_NULL_HANDLE;
    VkPipeline uiPipeline = VK_NULL_HANDLE;
    struct UiBuffers {
        GpuBufferHandle vertices;
        GpuBufferHandle indices;
        uint64_t vertexCapacity = 0;
        uint64_t indexCapacity = 0;
    };
    UiBuffers uiBuffers[GpuDevice::FRAMES_IN_FLIGHT];
    int64_t uiDraws = 0;
    int64_t uiVertices = 0;
    // Task 9.5: the game UI layer (RmlUi through runtime/ui_runtime), drawn by the graph pass
    // `ui_rml` with the same pipeline, 32-bit indices and one buffer pair per frame slot. It needs
    // the UNORM view of the target like the ImGui overlay.
    bool uiLayerEnabled = false;
    UiBuffers layerBuffers[GpuDevice::FRAMES_IN_FLIGHT];
    int64_t layerDraws = 0;
    int64_t layerVertices = 0;
    const UiLayer *layerData = nullptr;
    VkBuffer layerIndexBuffer = VK_NULL_HANDLE;
    uint64_t layerVertexAddress = 0;
    bool uiTarget() const { return uiEnabled || uiLayerEnabled; }
    bool prepareUiLayer(
        const RenderView &view); // fills this slot's buffers; true when there is something to draw
    void recordUiLayer(VkCommandBuffer commands);
    bool createUiPipeline(std::string *error);
    void updateUiTextures(ImDrawData *data);
    bool prepareUi(const RenderView &view);  // builds the UI and fills this slot's buffers; true
                                             // when there is something to draw
    void recordUi(VkCommandBuffer commands); // the draw commands of what prepareUi found (inside
                                             // the graph's ui pass)
    ImDrawData *uiData = nullptr;
    VkBuffer uiIndexBuffer = VK_NULL_HANDLE;
    uint64_t uiVertexAddress = 0;
    void destroyUi();

    // Render graph (Task 5.4b, decision 029): rebuilt every frame; the long-lived resources carry
    // their state from frame to frame.
    RenderGraph graph;
    RgState depthState;
    RgState hdrState;
    RgState targetState;
    RgState readbackState;
    RgState hdrReadbackState;
    int64_t graphPasses = 0; // the last frame's graph: passes that ran, barriers recorded,
                             // transient images, passes culled
    int64_t graphBarriers = 0;
    int64_t graphTransients = 0;
    int64_t graphCulled = 0;

    // Cascaded shadow maps (Task 5.5, decision 034): one D32 2D array with a layer per cascade,
    // written by the `shadow` pass, read by the lit shader through set 2 (the array view and a
    // comparison sampler). Created once, with the pipelines, at RendererConfig::shadowMapSize.
    uint32_t shadowSize = 2048;
    GpuImageHandle shadowMap;
    VkImage shadowImage = VK_NULL_HANDLE;
    VkImageView shadowArrayView = VK_NULL_HANDLE;
    VkImageView shadowLayerViews[MAX_SHADOW_CASCADES] = {};
    VkSampler shadowSampler = VK_NULL_HANDLE;
    VkDescriptorSetLayout shadowSetLayout = VK_NULL_HANDLE;
    VkDescriptorSet shadowSet = VK_NULL_HANDLE;
    VkPipeline shadowPipeline = VK_NULL_HANDLE;
    RgState shadowState;
    ShadowCascades cascades;
    bool litThisFrame =
        false; // the last prepared frame draws meshes with the lit shader (it reads the shadow map)
    bool shadowsThisFrame = false; // ... and the shadow pass runs for it
    bool shadowWarned = false;
    std::vector<PreparedDraw>
        shadowCasters;           // this frame's casters, in the draw buffer after the colour draws
    uint32_t shadowDrawBase = 0; // draw buffer index of the first caster
    int64_t shadowDrawCalls = 0; // casters x cascades recorded into the last shadow pass
    int64_t shadowCasterCount = 0;  // casters of the last frame
    int64_t shadowCascadeCount = 0; // cascades of the last frame (0 = no shadow pass)
    // Task 5.6, the atlas of spot and point light shadows (decision 035): one D32 image cut into
    // square tiles, written by the `shadow_atlas` pass (one render pass, a viewport per tile), read
    // by the lit shader through set 2 binding 2. Created once with the pipelines.
    uint32_t atlasSize = 2048;
    uint32_t atlasTile = 512;
    GpuImageHandle atlasMap;
    VkImage atlasImage = VK_NULL_HANDLE;
    VkImageView atlasView = VK_NULL_HANDLE;
    VkPipeline atlasViewPipeline =
        VK_NULL_HANDLE; // the inset that shows the atlas (RenderView::shadow.showAtlas)
    RgState atlasState;
    AtlasPlan atlasPlan;
    bool atlasThisFrame = false; // the last prepared frame renders the atlas pass
    int64_t atlasLightCount = 0; // lights shadowed through the atlas in the last frame
    int64_t atlasDropped = 0;    // lights that asked and did not fit
    int64_t atlasDrawCalls = 0;  // casters x tiles recorded into the last atlas pass
    bool createShadowResources(std::string *error);
    bool createMeshletPipelines(std::string *error); // Task 10.6: the first time render.meshlets is
                                                     // on (the eager pipelines stay 43)
    // Task 5.7, the environment lighting (decision 036): the precomputed maps and their compute
    // bake (engine/src/render/environment.hpp), baked by the graph's `ibl` pass when the settings
    // changed, read by the lit shader (set 2, bindings 3 to 6) and by the sky background (binding
    // 7).
    Environment environment;
    // Task 5.8: the post chain (replaces the blit when it exists), its long-lived images' graph
    // states, the sRGB view of the target it draws into
    Post post;
    Skinning skinning;   // Task 7.8c
    GeometryArena arena; // Task 10.2: all vertices and indices
    // Task 10.3b: GPU culling. A bucket is one indirect list: the draws of the meshes of one arena
    // chunk (one index buffer) and one cull side.
    GpuCulling culling;
    Hiz hiz; // Task 10.4: the depth pyramid of the occlusion culling
    // Task 11.1 (decision 092): motion vectors and the sub-pixel jitter. `motion` owns the velocity
    // image and the camera pass; the draws that move are drawn over it with velocityPipelines
    // ([double sided]) in the pass velocity_objects. Task 11.7 (decision 098): GTAO. `gtao` owns
    // the images and pipelines; the full resolution result is read by the lit shader (set 2,
    // binding 8) and written by the compute pass `gtao` before the scene pass.
    Gtao gtao;
    RgState aoState;
    bool gtaoThisFrame =
        false; // the last prepared frame runs the pass and the lit shader reads its result
    Gtao::Push gtaoPush{};
    int64_t gtaoFrames = 0;
    void writeAoDescriptor();
    // Task 11.8b (decision 102): screen-space reflections. `ssr` (max depth pyramid and colour
    // history) is made the first frame that traces; the lit shader reads both (set 2, bindings 10
    // and 11), the passes ssr_hiz (before the scene pass) and ssr_history (after the particles)
    // write them.
    Ssr ssr;
    bool ssrThisFrame = false;    // the last prepared frame traces
    bool ssrFailed = false;       // creating the resources failed once: not tried again
    bool ssrHistoryValid = false; // the history holds the last frame
    float ssrScale =
        1.0f; // 1 / the exposure of the frame: the history keeps scene-referred radiance
    int64_t ssrFrames = 0;
    uint32_t ssrSteps = 0;
    void writeSsrDescriptors();
    // Task 11.10 (decision 106): volumetric fog. `fog` (froxel volumes and pipelines) is made the
    // first frame the fog is on; nothing exists before. The scene pass, the Blend materials and the
    // sky read the integrated volume (set 2, binding 12); the compute passes fog_scatter and
    // fog_integrate write it.
    Fog fog;
    RgState fogState;
    bool fogThisFrame =
        false; // the last prepared frame runs the passes and the shaders apply the volume
    bool fogFailed = false;       // creating the resources failed once: not tried again
    bool fogHistoryValid = false; // the last frame ran the fog (its scatter image is the history)
    bool fogDescriptorWritten = false;
    Fog::Push fogPush{};
    int64_t fogFrames = 0;
    uint32_t fogVolumeCount = 0;
    float fogNear = 0.0f;
    float fogFar = 0.0f;
    void writeFogDescriptor();
    MotionVectors motion;
    CameraFx fx; // Task 13.2b (decision 129): depth of field and motion blur
    bool dofThisFrame = false;
    bool motionBlurThisFrame = false;
    int64_t dofFrames = 0;
    int64_t motionBlurFrames = 0;
    RgState velocityState;
    VkPipeline velocityPipelines[2] = {};
    std::vector<PreparedDraw>
        movingDraws; // this frame's draws with motion of their own (opaque and masked, any path)
    bool motionThisFrame = false; // the last prepared frame writes motion vectors
    bool jitterThisFrame = false; // ... and jitters its projection
    float jitterNdc[2] = {0.0f, 0.0f};
    uint32_t jitterIndex =
        0; // position in the Halton(2, 3) sequence of the last jittered frame (1..JITTER_PHASES)
    float velocityReproject[16] =
        {}; // this frame's jittered clip -> the previous frame's clip (the camera pass)
    int64_t motionFrames = 0;  // frames with motion vectors so far
    int64_t motionObjects = 0; // the last frame's draws in velocity_objects
    // Task 11.2 (decision 093): temporal anti-aliasing into two ping-pong histories; the post chain
    // reads the one written this frame (input 1 + parity)
    Taa taa;
    RgState historyStates[2];
    uint32_t taaParity = 0;       // the history the last TAA frame wrote
    bool taaThisFrame = false;    // the last prepared frame resolves with TAA
    bool taaHistoryValid = false; // the history holds a frame of this size and view (false after a
                                  // resize, a cut or a frame without TAA)
    bool taaResetThisFrame = false;
    int64_t taaFrames = 0;
    int64_t taaResets = 0;
    // Task 11.4 (decision 095): clustered lights. `clusters` owns the lists and the compute pass;
    // the frame's decision and its numbers are below.
    LightClusters clusters;
    bool clustersThisFrame =
        false; // the last prepared frame runs the pass light_clusters (lights and/or decals)
    bool lightsClusteredThisFrame = false; // ... and the lit shader reads the light lists
    uint32_t clusterLightCount = 0;        // ... and so many lights go into the pass
    int64_t clusterFrames = 0;             // frames with clusters so far
    uint32_t lightLimit(const RenderView &view) const;
    float clusterRange[2] = {0.1f,
                             100.0f}; // near and far of the slices (LightClusters::depthRange)
    LightClusters::Addresses clusterAddresses;
    // Task 11.5 (decision 096): decals. The frame's selection (indices into RenderList::decals,
    // oldest first) and the built-in bullet hole.
    std::vector<uint32_t> decalSelected;
    bool decalsThisFrame = false;
    int64_t decalFrames = 0;   // frames with decals so far
    int64_t decalsShaded = 0;  // decals uploaded so far (one per decal per frame)
    int64_t decalsDropped = 0; // over the limit, too far away or without a usable material, so far
    uint32_t decalCountThisFrame = 0;
    uint32_t decalDroppedThisFrame = 0;
    uint32_t decalSubmittedThisFrame = 0;
    // Task 11.6 (decision 097): GPU particles. `particles` is made on the first frame that has an
    // emitter (pipelines and pool); the effect table is kept here so it can be handed over then.
    Particles particles;
    std::vector<ParticleEffect> particleEffects;
    bool particlesThisFrame =
        false; // the last prepared frame runs the passes particles_sim and particles
    bool particlesFailed = false; // creating them failed once: not tried again
    bool particleDebugThisFrame = false;
    uint32_t particleEmittersThisFrame = 0;
    int64_t particleFrames = 0;
    // Task 11.8a (decision 100): reflection probes. `probes` is made when the first bake runs. Slot
    // i holds the probe at position i of the list.
    struct ProbeSlot {
        bool baked = false;
        uint32_t id = 0;
        uint32_t version = 0;
        uint32_t resolution = 0;
        float position[3] = {0, 0, 0};
        uint64_t environmentKey = 0;
    };
    ReflectionProbes probes;
    ProbeSlot probeSlots[ReflectionProbes::MAX_PROBES];
    std::vector<uint32_t> probeRequested; // ids to bake again at the next opportunity
    bool probeRequestAll = false;
    bool probeBaking = false; // inside a bake (its six frames are ordinary frames of this renderer)
    bool probeFailed = false; // creating the probe resources failed once: not tried again
    int64_t lightmapDrawsThisFrame =
        0; // Task 11.9c: draws that read a lightmap, and the atlases they use
    int64_t lightmapAtlasesThisFrame = 0;
    bool probesThisFrame = false;
    uint32_t probeCountThisFrame = 0;
    uint32_t probeSubmittedThisFrame = 0;
    uint32_t probeDroppedThisFrame = 0;
    int64_t probeBakes = 0;
    int64_t probeFrames = 0;      // frames that shaded probes
    double probeBakeMsLast = 0.0; // the last bake of one probe, in milliseconds
    double probeBakeMsTotal = 0.0;
    void writeProbeDescriptor();
    MaterialHandle decalMaterial; // the bullet hole, made when the first decal without a material
                                  // of its own is submitted
    TextureHandle decalTextures[2];
    bool createTaaTargets(std::string *error);
    // Task 11.3 (decision 094): the scene renders at sceneWidth x sceneHeight (scaleApplied of the
    // target); the target, the post chain, the TAA histories and the UI stay at width x height. FSR
    // 1 (EASU without TAA, RCAS after the tonemap) owns its images, created when a frame needs
    // them.
    Fsr fsr;
    RgState upscaledState, ldrState;
    uint32_t sceneWidth = 0, sceneHeight = 0;
    float scaleApplied = 1.0f;
    uint32_t jitterPhases = 16;
    bool upscaleThisFrame = false;
    bool rcasThisFrame = false;
    int64_t easuFrames = 0;
    int64_t rcasFrames = 0;
    int64_t scaleChanges = 0;
    void applyScale(const RenderView &view); // picks the internal size for this view and recreates
                                             // the target when it changed
    struct IndirectBucket {
        VkBuffer indexBuffer = VK_NULL_HANDLE;
        bool doubleSided = false;
        uint32_t capacity = 0; // instances that can land in it
    };
    std::vector<IndirectBucket> buckets;
    bool gpuCullThisFrame = false;
    MeshletStore meshlets; // Task 10.6
    uint64_t nextMeshletId = 1;
    VkShaderStageFlags pushStages =
        VK_SHADER_STAGE_VERTEX_BIT |
        VK_SHADER_STAGE_FRAGMENT_BIT; // + task and mesh with VK_EXT_mesh_shader
    bool meshletsThisFrame = false;   // the indirect draws go through the task and mesh stages
    bool meshletsOk = true;           // every culled draw of the frame has meshlets
    bool meshletPipelinesFailed = false;
    int64_t pipelinesAtFrameStart =
        0; // Task 10.9: gpu.pipelines when the last renderFrame began; the stat is the difference
    bool occlusionThisFrame =
        false; // the culling runs in two phases around a second depth pre-pass
    bool captureVisibleThisFrame = false;
    std::vector<uint8_t> cpuVisible; // captured frames: 1 per position in RenderList::draws that
                                     // the CPU path recorded
    uint32_t preparedSlot = 0;       // the frame slot of the last prepareDraws
    int64_t gpuCullInstances = 0;    // the last frame's instances tested on the GPU
    RgState bloomState;
    RgState histogramState;
    RgState exposureState;
    VkImageView targetView = VK_NULL_HANDLE;
    bool postThisFrame = false; // the last frame ran exposure, bloom and the tonemapper (lit view
                                // with PostSettings::enabled)
    Post::Params postParams;
    int64_t postFrames = 0;
    EnvironmentSettings envThisFrame; // what the last prepared frame's maps and shader use (an HDRI
                                      // that failed to load is Off here)
    RgState environmentState;
    RgState irradianceState;
    RgState specularState;
    RgState brdfState;
    bool iblThisFrame = false; // the last prepared frame bakes the maps (pass `ibl`)
    VkPipeline skyPipeline = VK_NULL_HANDLE;
    int64_t skyDraws = 0;                      // sky backgrounds drawn so far
    std::shared_ptr<const HdrImage> envFailed; // an HDRI that could not be uploaded

    bool createTarget(uint32_t newWidth, uint32_t newHeight, std::string *error);
    void retireTarget();  // the GPU may still use it: freed once the frames in flight are done
    void destroyTarget(); // the GPU is idle or never used it: freed now
    bool createPipelines(std::string *error);
    bool createQuadPipeline(std::string *error);
    void destroyTextureObjects(TextureEntry &texture); // the GPU is idle
    void savePipelineCache();
    void destroyPipelines();
};

namespace {

// Task 11.1: MeshDraw::previousModel left as the identity means "did not move" (the documented
// contract): the draw's own model then
const float *previousModelOf(const MeshDraw &draw) {
    static constexpr float IDENTITY[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    return std::memcmp(draw.previousModel, IDENTITY, sizeof(IDENTITY)) == 0 ? draw.model
                                                                            : draw.previousModel;
}

// Task 11.1: the jitter repeats after this many frames
constexpr uint32_t JITTER_PHASES = 16;

// Task 11.1: the radical inverse of `index` in `base` (the Halton sequence), in [0, 1)
float halton(uint32_t index, uint32_t base) {
    float result = 0.0f;
    float fraction = 1.0f / static_cast<float>(base);
    while (index > 0) {
        result += fraction * static_cast<float>(index % base);
        index /= base;
        fraction /= static_cast<float>(base);
    }
    return result;
}

// The size of the push constant range shared by the mesh, quad and UI pipelines: the 128 bytes
// every Vulkan 1.3 device guarantees.
constexpr uint32_t PUSH_CONSTANT_BYTES = 128;

// What shaders/mesh.slang and pbr.slang read from the push constants (Task 5.1, 5.2): the addresses
// of the draw and material buffers, of the mesh's vertices, of the scene record and the lights
// (both in the scene buffer), and which draw of the draw buffer this is.
constexpr uint32_t MESH_VIEW_FLAG_NORMALS = 1u << 0;
constexpr uint32_t MESH_VIEW_FLAG_COUNT_OVERDRAW = 1u << 1; // Task 5.3
constexpr uint32_t MESH_VIEW_FLAG_CONE =
    1u
    << 9; // Task 10.6: the task stage may cull meshlets by their normal cone (single-sided draws)
constexpr uint32_t MESH_VIEW_FLAG_COUNT_MESHLETS = 1u << 10;
constexpr uint32_t MESH_VIEW_FLAG_INDIRECT =
    1u << 8; // Task 10.3b: the draw comes from an indirect list (firstInstance = the instance slot)
struct MeshPushConstants {
    uint64_t drawAddress;
    uint64_t materialAddress;
    uint64_t vertexAddress;
    uint64_t sceneAddress;
    uint64_t lightAddress;
    uint64_t overdrawAddress; // Task 5.3: the fragment counter (0 when not counting)
    uint64_t sourceAddress;   // Task 10.3b: the CullSource table, read when viewFlags has
                              // MESH_VIEW_FLAG_INDIRECT (0 otherwise)
    uint32_t drawIndex;
    uint32_t viewFlags;           // MESH_VIEW_FLAG_*
    uint64_t meshletAddress;      // Task 10.6: MeshletTables, the task and mesh stages
    uint64_t meshCommandAddress;  //   the indirect list (mesh task commands) of the draw: word 3 of
                                  //   command commandBase + DrawIndex is the instance slot
    uint64_t meshletStatsAddress; //   three counters, only with MESH_VIEW_FLAG_COUNT_MESHLETS
    uint32_t commandBase;
    uint32_t pad;
};
static_assert(sizeof(MeshPushConstants) == 96);
static_assert(sizeof(MeshPushConstants) <= PUSH_CONSTANT_BYTES);

// out = a * b, all column-major 4x4
void multiply(const float *a, const float *b, float *out) {
    float result[16];
    for (int column = 0; column < 4; ++column) {
        for (int row = 0; row < 4; ++row) {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k) {
                sum += a[k * 4 + row] * b[column * 4 + k];
            }
            result[column * 4 + row] = sum;
        }
    }
    std::memcpy(out, result, sizeof(result));
}

// What shaders/textured.slang reads from the push constants: 80 bytes (the block is padded to a
// multiple of 16).
struct QuadPushConstants {
    float mvp[16];
    float uvScale[2];
    uint32_t textureIndex; // slot in the bindless texture array
    uint32_t padding;
};
static_assert(sizeof(QuadPushConstants) == 80);

constexpr GpuFormat TARGET_FORMAT = GpuFormat::Rgba8Srgb;
constexpr VkFormat HDR_VK_FORMAT =
    VK_FORMAT_R16G16B16A16_SFLOAT; // GpuFormat::Rgba16Float: what the scene pipelines draw into

// IEEE half to float (the readback of the scene target)
float halfToFloat(uint16_t h) {
    const uint32_t sign = (h >> 15) & 1u;
    const uint32_t exponent = (h >> 10) & 0x1Fu;
    const uint32_t mantissa = h & 0x3FFu;
    float value;
    if (exponent == 0) {
        value = std::ldexp(static_cast<float>(mantissa), -24); // zero and subnormals
    } else if (exponent == 31) {
        value = mantissa == 0 ? std::numeric_limits<float>::infinity()
                              : std::numeric_limits<float>::quiet_NaN();
    } else {
        value = std::ldexp(static_cast<float>(mantissa | 0x400u), static_cast<int>(exponent) - 25);
    }
    return sign != 0 ? -value : value;
}
constexpr VkFormat DEPTH_VK_FORMAT = VK_FORMAT_D32_SFLOAT; // GpuFormat::Depth32Float
constexpr float DEPTH_CLEAR = 0.0f;                        // reversed-Z: the far plane
constexpr const char *PIPELINE_CACHE_PATH = "cache://pipeline_cache.bin";

VkImageMemoryBarrier2 imageBarrier(VkImage image, VkImageLayout from, VkImageLayout to,
                                   VkPipelineStageFlags2 srcStage, VkAccessFlags2 srcAccess,
                                   VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess,
                                   VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT,
                                   uint32_t layers = 1, uint32_t levels = 1) {
    VkImageMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    barrier.srcStageMask = srcStage;
    barrier.srcAccessMask = srcAccess;
    barrier.dstStageMask = dstStage;
    barrier.dstAccessMask = dstAccess;
    barrier.oldLayout = from;
    barrier.newLayout = to;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = {aspect, 0, levels, 0, layers};
    return barrier;
}

VkBufferMemoryBarrier2 bufferBarrier(VkBuffer buffer, VkPipelineStageFlags2 srcStage,
                                     VkAccessFlags2 srcAccess, VkPipelineStageFlags2 dstStage,
                                     VkAccessFlags2 dstAccess) {
    VkBufferMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
    barrier.srcStageMask = srcStage;
    barrier.srcAccessMask = srcAccess;
    barrier.dstStageMask = dstStage;
    barrier.dstAccessMask = dstAccess;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.buffer = buffer;
    barrier.offset = 0;
    barrier.size = VK_WHOLE_SIZE;
    return barrier;
}

void pipelineBarrier(VkCommandBuffer commands, const VkImageMemoryBarrier2 *images,
                     uint32_t imageCount, const VkBufferMemoryBarrier2 *buffers,
                     uint32_t bufferCount) {
    VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.imageMemoryBarrierCount = imageCount;
    dependency.pImageMemoryBarriers = images;
    dependency.bufferMemoryBarrierCount = bufferCount;
    dependency.pBufferMemoryBarriers = buffers;
    vkCmdPipelineBarrier2(commands, &dependency);
}

// Task 5.4b: the render graph planner speaks in RgAccess; these turn its barriers into Vulkan.
VkPipelineStageFlags2 vkStages(uint32_t stages) {
    VkPipelineStageFlags2 flags = 0;
    if ((stages & RG_STAGE_TRANSFER) != 0) {
        flags |= VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_BLIT_BIT;
    }
    if ((stages & RG_STAGE_COLOR_OUTPUT) != 0) {
        flags |= VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    }
    if ((stages & RG_STAGE_FRAGMENT_TESTS) != 0) {
        flags |= VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                 VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
    }
    if ((stages & RG_STAGE_FRAGMENT_SHADER) != 0) {
        flags |= VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    }
    if ((stages & RG_STAGE_COMPUTE_SHADER) != 0) {
        flags |= VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    }
    if ((stages & RG_STAGE_HOST) != 0) {
        flags |= VK_PIPELINE_STAGE_2_HOST_BIT;
    }
    if ((stages & RG_STAGE_ALL) != 0) {
        flags |= VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    }
    return flags;
}

VkAccessFlags2 vkAccess(RgAccess access) {
    switch (access) {
    case RgAccess::ColorTarget:
        return VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    case RgAccess::DepthTarget:
        return VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
               VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    case RgAccess::SampledRead:
        return VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
    case RgAccess::StorageWrite:
        return VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    case RgAccess::TransferSrc:
        return VK_ACCESS_2_TRANSFER_READ_BIT;
    case RgAccess::TransferDst:
        return VK_ACCESS_2_TRANSFER_WRITE_BIT;
    case RgAccess::HostRead:
        return VK_ACCESS_2_HOST_READ_BIT;
    default:
        return 0;
    }
}

VkImageLayout vkLayout(RgAccess access, VkImageAspectFlags aspect) {
    switch (access) {
    case RgAccess::ColorTarget:
        return VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    case RgAccess::DepthTarget:
        return VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    case RgAccess::SampledRead:
        return (aspect & VK_IMAGE_ASPECT_DEPTH_BIT) != 0
                   ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                   : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    case RgAccess::StorageWrite:
        return VK_IMAGE_LAYOUT_GENERAL;
    case RgAccess::TransferSrc:
        return VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    case RgAccess::TransferDst:
        return VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    case RgAccess::Present:
        return VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    default:
        return VK_IMAGE_LAYOUT_UNDEFINED;
    }
}

// The Vulkan objects behind the graph's resource ids of the frame being recorded.
struct GraphResources {
    std::vector<VkImage> images;
    std::vector<VkBuffer> buffers;
    std::vector<VkImageAspectFlags> aspects;
    std::vector<uint32_t> layers;
    std::vector<uint32_t> levels;
    void set(RgResource id, VkImage image, VkBuffer buffer, VkImageAspectFlags aspect,
             uint32_t layerCount = 1, uint32_t levelCount = 1) {
        if (images.size() <= id) {
            images.resize(id + 1, VK_NULL_HANDLE);
            buffers.resize(id + 1, VK_NULL_HANDLE);
            aspects.resize(id + 1, VK_IMAGE_ASPECT_COLOR_BIT);
            layers.resize(id + 1, 1);
            levels.resize(id + 1, 1);
        }
        images[id] = image;
        buffers[id] = buffer;
        aspects[id] = aspect;
        layers[id] = layerCount;
        levels[id] = levelCount;
    }
};

void recordGraphBarriers(VkCommandBuffer commands, const std::vector<RgBarrier> &barriers,
                         const GraphResources &resources) {
    if (barriers.empty()) {
        return;
    }
    std::vector<VkImageMemoryBarrier2> imageBarriers;
    std::vector<VkBufferMemoryBarrier2> bufferBarriers;
    for (const RgBarrier &barrier : barriers) {
        VkPipelineStageFlags2 srcStage = 0;
        VkAccessFlags2 srcAccess =
            0; // only writes need to be made available; reads need the execution dependency alone
        for (uint32_t bit = 0; bit < static_cast<uint32_t>(RgAccess::Count_); ++bit) {
            if ((barrier.srcAccesses & (1u << bit)) != 0) {
                const RgAccess earlier = static_cast<RgAccess>(bit);
                srcStage |= vkStages(rgAccessStages(earlier));
                if (rgAccessWrites(earlier)) {
                    srcAccess |= vkAccess(earlier);
                }
            }
        }
        const VkPipelineStageFlags2 dstStage = vkStages(rgAccessStages(barrier.dst));
        const VkAccessFlags2 dstAccess = vkAccess(barrier.dst);
        if (resources.images[barrier.resource] != VK_NULL_HANDLE) {
            const VkImageAspectFlags aspect = resources.aspects[barrier.resource];
            imageBarriers.push_back(imageBarrier(
                resources.images[barrier.resource], vkLayout(barrier.srcLayout, aspect),
                vkLayout(barrier.dst, aspect), srcStage, srcAccess, dstStage, dstAccess, aspect,
                resources.layers[barrier.resource], resources.levels[barrier.resource]));
        } else {
            bufferBarriers.push_back(bufferBarrier(resources.buffers[barrier.resource], srcStage,
                                                   srcAccess, dstStage, dstAccess));
        }
    }
    pipelineBarrier(commands, imageBarriers.data(), static_cast<uint32_t>(imageBarriers.size()),
                    bufferBarriers.data(), static_cast<uint32_t>(bufferBarriers.size()));
}

bool fail(std::string *error, std::string message) {
    STOK_LOG_ERROR(Render, "{}", message);
    if (error != nullptr) {
        *error = std::move(message);
    }
    return false;
}

} // namespace

Renderer::Renderer(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

Renderer::~Renderer() {
    if (!impl_) {
        return;
    }
    STOK_PROFILE_ZONE("Renderer destroy");
    impl_->device->waitIdle(); // frames in flight may still draw into the target
    impl_->meshes.forEach(
        [&](MeshHandle, MeshEntry &mesh) { impl_->device->destroyBuffer(mesh.skin); });
    impl_->meshes.clear();
    impl_->arena.destroy();
    impl_->destroyUi(); // its textures and buffers first: ImGui still points at the textures
    impl_->destroyFrameData();
    impl_->textures.forEach(
        [&](TextureHandle, TextureEntry &texture) { impl_->destroyTextureObjects(texture); });
    impl_->textures.clear();
    impl_->savePipelineCache();
    impl_->destroyPipelines();
    impl_->destroyTarget();
}

bool Renderer::Impl::createTarget(uint32_t newWidth, uint32_t newHeight, std::string *error) {
    GpuDevice::Impl &gpu = gpuInternal(*device);
    GpuImageDesc imageDesc;
    imageDesc.width = newWidth;
    imageDesc.height = newHeight;
    imageDesc.format = TARGET_FORMAT;
    imageDesc.usage =
        GpuImageUsage::TransferDst | GpuImageUsage::TransferSrc |
        GpuImageUsage::ColorTarget; // the tonemap pass draws it (the blit without vfs)
    if (uiTarget() || vfs != nullptr) {
        imageDesc.mutableFormat =
            true; // the UI and RCAS (Task 11.3) draw on it through a UNORM view of the sRGB image
    }
    const uint32_t sceneW = scaledSize(newWidth, scaleApplied);
    const uint32_t sceneH = scaledSize(newHeight, scaleApplied);
    imageDesc.tag = GpuMemoryTag::RenderTarget;
    imageDesc.name = "renderer.target";
    GpuImageHandle newTarget = device->createImage(imageDesc, error);
    if (newTarget.isNull()) {
        return false;
    }

    GpuBufferDesc bufferDesc;
    bufferDesc.size =
        static_cast<uint64_t>(newWidth) * newHeight * gpuFormatBytesPerPixel(TARGET_FORMAT);
    bufferDesc.usage = GpuBufferUsage::TransferDst;
    bufferDesc.location = GpuMemoryLocation::Readback;
    bufferDesc.tag = GpuMemoryTag::Readback;
    bufferDesc.name = "renderer.readback";
    GpuBufferHandle newReadback = device->createBuffer(bufferDesc, error);
    if (newReadback.isNull()) {
        device->destroyImage(newTarget);
        return false;
    }

    GpuImageDesc depthDesc;
    depthDesc.width = sceneW;
    depthDesc.height = sceneH;
    depthDesc.format = GpuFormat::Depth32Float;
    depthDesc.usage =
        GpuImageUsage::DepthTarget | GpuImageUsage::Sampled; // the depth pyramid reads it
    depthDesc.tag = GpuMemoryTag::RenderTarget;
    depthDesc.name = "renderer.depth";
    GpuImageHandle newDepth = device->createImage(depthDesc, error);
    if (newDepth.isNull()) {
        device->destroyImage(newTarget);
        device->destroyBuffer(newReadback);
        return false;
    }

    GpuImageDesc hdrDesc;
    hdrDesc.width = sceneW;
    hdrDesc.height = sceneH;
    hdrDesc.format = GpuFormat::Rgba16Float;
    hdrDesc.usage = GpuImageUsage::ColorTarget | GpuImageUsage::TransferSrc |
                    GpuImageUsage::Sampled | // the post chain reads it,
                    GpuImageUsage::Storage;  // compute debug views write it (Task 11.1)
    hdrDesc.tag = GpuMemoryTag::RenderTarget;
    hdrDesc.name = "renderer.hdr";
    GpuImageHandle newHdr = device->createImage(hdrDesc, error);
    GpuBufferHandle newHdrReadback;
    if (!newHdr.isNull()) {
        GpuBufferDesc hdrBufferDesc;
        hdrBufferDesc.size = static_cast<uint64_t>(newWidth) * newHeight *
                             gpuFormatBytesPerPixel(GpuFormat::Rgba16Float);
        hdrBufferDesc.usage = GpuBufferUsage::TransferDst;
        hdrBufferDesc.location = GpuMemoryLocation::Readback;
        hdrBufferDesc.tag = GpuMemoryTag::Readback;
        hdrBufferDesc.name = "renderer.hdr.readback";
        newHdrReadback = device->createBuffer(hdrBufferDesc, error);
    }
    if (newHdr.isNull() || newHdrReadback.isNull()) {
        device->destroyImage(newHdr);
        device->destroyImage(newTarget);
        device->destroyImage(newDepth);
        device->destroyBuffer(newReadback);
        return false;
    }

    VkImage newImage = VK_NULL_HANDLE;
    VkImage newDepthImage = VK_NULL_HANDLE;
    VkImage newHdrImage = VK_NULL_HANDLE;
    VkBuffer newBuffer = VK_NULL_HANDLE;
    VkBuffer newHdrBuffer = VK_NULL_HANDLE;
    {
        std::lock_guard lock(gpu.resourceMutex);
        newImage = gpu.images.get(newTarget)->image;
        newDepthImage = gpu.images.get(newDepth)->image;
        newHdrImage = gpu.images.get(newHdr)->image;
        newBuffer = gpu.buffers.get(newReadback)->buffer;
        newHdrBuffer = gpu.buffers.get(newHdrReadback)->buffer;
    }
    auto makeView = [&](VkImage source, VkFormat format, VkImageAspectFlags aspect,
                        const char *name, VkImageView *out) {
        VkImageViewCreateInfo viewInfo{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        viewInfo.image = source;
        viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        viewInfo.format = format;
        viewInfo.subresourceRange = {aspect, 0, 1, 0, 1};
        if (const VkResult result = vkCreateImageView(gpu.device.device, &viewInfo, nullptr, out);
            result != VK_SUCCESS) {
            fail(error,
                 std::format("cannot create the {} (VkResult {})", name, static_cast<int>(result)));
            return false;
        }
        gpu.setObjectName(VK_OBJECT_TYPE_IMAGE_VIEW, reinterpret_cast<uint64_t>(*out), name);
        return true;
    };
    VkImageView newDepthView = VK_NULL_HANDLE;
    VkImageView newHdrView = VK_NULL_HANDLE;
    VkImageView newUiView = VK_NULL_HANDLE;
    VkImageView newTargetView = VK_NULL_HANDLE;
    if (!makeView(newDepthImage, DEPTH_VK_FORMAT, VK_IMAGE_ASPECT_DEPTH_BIT, "renderer.depth.view",
                  &newDepthView) ||
        !makeView(newImage, VK_FORMAT_R8G8B8A8_SRGB, VK_IMAGE_ASPECT_COLOR_BIT,
                  "renderer.target.view", &newTargetView) ||
        !makeView(newHdrImage, HDR_VK_FORMAT, VK_IMAGE_ASPECT_COLOR_BIT, "renderer.hdr.view",
                  &newHdrView) ||
        ((uiTarget() || vfs != nullptr) &&
         !makeView(newImage, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT,
                   "renderer.target.ui_view", &newUiView))) {
        for (const VkImageView created : {newDepthView, newHdrView, newTargetView, newUiView}) {
            if (created != VK_NULL_HANDLE) {
                vkDestroyImageView(gpu.device.device, created, nullptr);
            }
        }
        device->destroyImage(newHdr);
        device->destroyBuffer(newHdrReadback);
        device->destroyImage(newTarget);
        device->destroyImage(newDepth);
        device->destroyBuffer(newReadback);
        return false;
    }

    target = newTarget;
    readback = newReadback;
    depth = newDepth;
    hdr = newHdr;
    hdrReadback = newHdrReadback;
    image = newImage;
    depthImage = newDepthImage;
    hdrImage = newHdrImage;
    readbackBuffer = newBuffer;
    hdrReadbackBuffer = newHdrBuffer;
    hdrView = newHdrView;
    depthView = newDepthView;
    uiView = newUiView;
    targetView = newTargetView;
    width = newWidth;
    height = newHeight;
    sceneWidth = sceneW;
    sceneHeight = sceneH;
    fsr.releaseImages(); // Task 11.3: they follow the sizes and point at the old scene target
    upscaledState = ldrState = {};
    captureRecorded = false; // the new readback buffer is empty
    depthState = hdrState = targetState = readbackState =
        hdrReadbackState = {}; // new images: undefined layout, nothing to wait for
    if (post.created()) { // the chain's images follow the size and its sets point at the new scene
                          // target
        bloomState = histogramState = exposureState = {};
        if (!post.resize(newWidth, newHeight, newHdrView, error)) {
            return false;
        }
    }
    if (hiz.created()) { // the pyramid follows the depth buffer
        if (!hiz.resize(sceneW, sceneH, newDepthView, error)) {
            return false;
        }
        culling.setPyramid(hiz.sampledView(), hiz.width(), hiz.height(), hiz.levels());
    }
    if (gtao.created()) { // Task 11.7: the occlusion images follow the depth buffer
        aoState = {};
        if (!gtao.resize(sceneW, sceneH, newDepthView, error)) {
            return false;
        }
        writeAoDescriptor();
    }
    if (ssr.created()) { // Task 11.8b: the pyramid follows the depth buffer, the history the scene
                         // target
        ssrHistoryValid = false;
        if (!ssr.resize(sceneW, sceneH, newDepthView, newHdrView, error)) {
            return false;
        }
        writeSsrDescriptors();
    }
    if (motion.created()) { // Task 11.1: the velocity image follows the target
        velocityState = {};
        if (!motion.resize(sceneW, sceneH, newDepthView, newHdrView, error)) {
            return false;
        }
    }
    if (fx.created() && motion.created() &&
        !fx.resize(sceneW, sceneH, newDepthView, motion.view(), newHdrView, error)) {
        return false;
    }
    if (particles.created() &&
        !particles.setDepth(newDepthView,
                            error)) { // Task 11.6: the soft fade reads the depth buffer
        return false;
    }
    return !taa.created() || createTaaTargets(error); // Task 11.2: the histories follow the target
}

// Task 11.7: binding 8 of the lit shader's set points at the GTAO result (the set may not exist yet
// while the first images are made)
void Renderer::Impl::writeAoDescriptor() {
    if (shadowSet == VK_NULL_HANDLE || !gtao.created()) {
        return;
    }
    const VkDescriptorImageInfo info{VK_NULL_HANDLE, gtao.resultView(),
                                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = shadowSet;
    write.dstBinding = 8;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    write.pImageInfo = &info;
    vkUpdateDescriptorSets(gpuInternal(*device).device.device, 1, &write, 0, nullptr);
}

// Task 11.10: binding 12 of the lit shader's set points at the integrated fog volume (read by the
// scene pass in SHADER_READ_ONLY; the GPU must be idle)
void Renderer::Impl::writeFogDescriptor() {
    if (shadowSet == VK_NULL_HANDLE || !fog.created()) {
        return;
    }
    const VkDescriptorImageInfo info{VK_NULL_HANDLE, fog.integratedView(),
                                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = shadowSet;
    write.dstBinding = 12;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    write.pImageInfo = &info;
    vkUpdateDescriptorSets(gpuInternal(*device).device.device, 1, &write, 0, nullptr);
    fogDescriptorWritten = true;
}

// Task 11.8b: bindings 10 and 11 of the lit shader's set point at the SSR pyramid and history (the
// GPU must be idle; the images stay in GENERAL)
void Renderer::Impl::writeSsrDescriptors() {
    if (shadowSet == VK_NULL_HANDLE || !ssr.created() || ssr.historyView() == VK_NULL_HANDLE) {
        return;
    }
    const VkDescriptorImageInfo infos[2] = {
        {VK_NULL_HANDLE, ssr.pyramidView(), VK_IMAGE_LAYOUT_GENERAL},
        {VK_NULL_HANDLE, ssr.historyView(), VK_IMAGE_LAYOUT_GENERAL}};
    VkWriteDescriptorSet writes[2]{};
    for (uint32_t i = 0; i < 2; ++i) {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = shadowSet;
        writes[i].dstBinding = 10 + i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        writes[i].pImageInfo = &infos[i];
    }
    vkUpdateDescriptorSets(gpuInternal(*device).device.device, 2, writes, 0, nullptr);
}

// Task 11.8a: binding 9 of the lit shader's set points at the probe cube array (the GPU must be
// idle: the set is shared by both frames in flight)
void Renderer::Impl::writeProbeDescriptor() {
    if (shadowSet == VK_NULL_HANDLE || !probes.created()) {
        return;
    }
    const VkDescriptorImageInfo info{VK_NULL_HANDLE, probes.arrayView(), VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = shadowSet;
    write.dstBinding = 9;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    write.pImageInfo = &info;
    vkUpdateDescriptorSets(gpuInternal(*device).device.device, 1, &write, 0, nullptr);
}

// Task 11.2: the TAA histories at the target size, read by the post chain as its inputs 1 and 2. A
// new history starts empty.
bool Renderer::Impl::createTaaTargets(std::string *error) {
    if (!taa.resize(width, height, sceneWidth, sceneHeight, hdrView, motion.view(), depthView,
                    post.exposureView(), hdrView, error)) {
        return false;
    }
    post.setInput(1, taa.historyView(0));
    post.setInput(2, taa.historyView(1));
    historyStates[0] = historyStates[1] = {};
    taaHistoryValid = false;
    return true;
}

// Loads the pipeline cache and the shaders and builds every pipeline the renderer draws with.
bool Renderer::Impl::createPipelines(std::string *error) {
    STOK_PROFILE_ZONE("Renderer createPipelines");
    GpuDevice::Impl &gpu = gpuInternal(*device);
    std::string message;
    if (const std::optional<std::vector<uint8_t>> cached =
            vfs->readFile(PIPELINE_CACHE_PATH, nullptr)) {
        loadedCacheBytes = cached->size();
        if (!device->loadPipelineCache(cached->data(), cached->size(), &message)) {
            return fail(error, message);
        }
    }

    VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    if (const VkResult result =
            vkCreatePipelineLayout(gpu.device.device, &layoutInfo, nullptr, &emptyLayout);
        result != VK_SUCCESS) {
        return fail(error, std::format("cannot create the pipeline layout (VkResult {})",
                                       static_cast<int>(result)));
    }

    const std::string shaderPath = "engine://shaders/triangle.spv";
    std::string readError;
    const std::optional<std::vector<uint8_t>> spirv = vfs->readFile(shaderPath, &readError);
    if (!spirv) {
        return fail(error, std::format("cannot load shader {}: {}", shaderPath, readError));
    }
    VkShaderModule module =
        gpu.createShaderModule(spirv->data(), spirv->size(), "triangle.spv", message);
    if (module == VK_NULL_HANDLE) {
        return fail(error, message);
    }
    GpuGraphicsPipelineDesc desc;
    desc.name = "pipeline.triangle";
    desc.layout = emptyLayout;
    desc.vertex = module; // one module holds both entry points
    desc.fragment = module;
    desc.colorFormats = {HDR_VK_FORMAT};
    desc.depthFormat = DEPTH_VK_FORMAT; // the pass has a depth attachment; the triangle neither
                                        // tests nor writes it
    desc.cullMode = VK_CULL_MODE_NONE;
    trianglePipeline = gpu.createGraphicsPipeline(desc, message);
    vkDestroyShaderModule(gpu.device.device, module, nullptr); // a pipeline keeps its own copy
    if (trianglePipeline == VK_NULL_HANDLE) {
        return fail(error, message);
    }

    // The mesh pipeline: vertex pulling, so no vertex input; the matrix and the vertex buffer
    // address are push constants. It shares the quad pipeline's layout (bindless textures,
    // samplers, 128 bytes of push constants), so that is created first.
    if (!createQuadPipeline(error) || !createDebugLinePipelines(error)) {
        return false;
    }
    const std::string meshPath = "engine://shaders/mesh.spv";
    const std::optional<std::vector<uint8_t>> meshSpirv = vfs->readFile(meshPath, &readError);
    if (!meshSpirv) {
        return fail(error, std::format("cannot load shader {}: {}", meshPath, readError));
    }
    module = gpu.createShaderModule(meshSpirv->data(), meshSpirv->size(), "mesh.spv", message);
    if (module == VK_NULL_HANDLE) {
        return fail(error, message);
    }
    GpuGraphicsPipelineDesc meshDesc;
    meshDesc.name = "pipeline.mesh";
    meshDesc.layout = quadLayout;
    meshDesc.vertex = module;
    meshDesc.fragment = module;
    meshDesc.colorFormats = {HDR_VK_FORMAT};
    meshDesc.depthFormat = DEPTH_VK_FORMAT;
    meshDesc.depthTest =
        true; // reversed-Z: nearer fragments have the larger value, so GREATER passes (the default)
    meshDesc.depthWrite = true;
    meshDesc.cullMode = VK_CULL_MODE_BACK_BIT;
    // The view-projection flips y for Vulkan's clip space, so a triangle that is counter-clockwise
    // seen from outside (Y up) is counter-clockwise on screen too, which is what frontFace is
    // measured in.
    meshDesc.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    meshPipeline = gpu.createGraphicsPipeline(meshDesc, message);
    if (meshPipeline != VK_NULL_HANDLE) {
        meshDesc.name = "pipeline.mesh_double_sided";
        meshDesc.cullMode = VK_CULL_MODE_NONE;
        meshPipelineDoubleSided = gpu.createGraphicsPipeline(meshDesc, message);
    }
    if (meshPipelineDoubleSided != VK_NULL_HANDLE) {
        meshDesc.name = "pipeline.mesh_wireframe";
        meshDesc.wireframe = true;
        meshWireframePipeline = gpu.createGraphicsPipeline(meshDesc, message);
        meshDesc.wireframe = false;
    }
    vkDestroyShaderModule(gpu.device.device, module, nullptr);
    if (meshPipeline == VK_NULL_HANDLE || meshPipelineDoubleSided == VK_NULL_HANDLE ||
        meshWireframePipeline == VK_NULL_HANDLE) {
        return fail(error, message);
    }

    // Task 5.2: the lit shader, one pipeline per kind of material (opaque or blend, single or
    // double sided). Blend draws test depth but do not write it.
    const std::string pbrPath = "engine://shaders/pbr.spv";
    const std::optional<std::vector<uint8_t>> pbrSpirv = vfs->readFile(pbrPath, &readError);
    if (!pbrSpirv) {
        return fail(error, std::format("cannot load shader {}: {}", pbrPath, readError));
    }
    module = gpu.createShaderModule(pbrSpirv->data(), pbrSpirv->size(), "pbr.spv", message);
    if (module == VK_NULL_HANDLE) {
        return fail(error, message);
    }
    meshDesc.fragment = module;
    meshDesc.vertex = module;
    bool litOk = true;
    for (int blend = 0; blend < 2 && litOk; ++blend) {
        for (int doubleSided = 0; doubleSided < 2 && litOk; ++doubleSided) {
            meshDesc.name = std::format("pipeline.pbr{}{}", blend ? "_blend" : "",
                                        doubleSided ? "_double_sided" : "");
            meshDesc.blend = blend != 0;
            meshDesc.depthWrite = blend == 0;
            meshDesc.cullMode = doubleSided ? VK_CULL_MODE_NONE : VK_CULL_MODE_BACK_BIT;
            litPipelines[blend][doubleSided] = gpu.createGraphicsPipeline(meshDesc, message);
            litOk = litPipelines[blend][doubleSided] != VK_NULL_HANDLE;
        }
    }
    // Task 5.3: the lit opaque pipelines that run after the depth pre-pass (EQUAL, no depth write),
    // and the pre-pass pipelines themselves. The pre-pass takes its vertex stage from this same
    // module, so both passes compute bit-identical depths.
    if (litOk) {
        meshDesc.blend = false;
        meshDesc.depthWrite = false;
        meshDesc.depthCompare = VK_COMPARE_OP_EQUAL;
        meshDesc.fragmentEntry = "fsMainEqual"; // no discard, early depth test
        for (int doubleSided = 0; doubleSided < 2 && litOk; ++doubleSided) {
            meshDesc.name = std::format("pipeline.pbr_equal{}", doubleSided ? "_double_sided" : "");
            meshDesc.cullMode = doubleSided ? VK_CULL_MODE_NONE : VK_CULL_MODE_BACK_BIT;
            litEqualPipelines[doubleSided] = gpu.createGraphicsPipeline(meshDesc, message);
            litOk = litEqualPipelines[doubleSided] != VK_NULL_HANDLE;
        }
    }
    VkShaderModule depthModule = VK_NULL_HANDLE;
    if (litOk) {
        const std::string depthPath = "engine://shaders/depth.spv";
        const std::optional<std::vector<uint8_t>> depthSpirv = vfs->readFile(depthPath, &readError);
        if (!depthSpirv) {
            message = std::format("cannot load shader {}: {}", depthPath, readError);
            litOk = false;
        } else {
            depthModule = gpu.createShaderModule(depthSpirv->data(), depthSpirv->size(),
                                                 "depth.spv", message);
            litOk = depthModule != VK_NULL_HANDLE;
        }
    }
    if (litOk) {
        GpuGraphicsPipelineDesc depthDesc = meshDesc;
        depthDesc.fragment = depthModule;
        depthDesc.fragmentEntry = "fsMain";
        depthDesc.colorFormats = {}; // depth only
        depthDesc.depthWrite = true;
        depthDesc.depthCompare = VK_COMPARE_OP_GREATER;
        for (int doubleSided = 0; doubleSided < 2 && litOk; ++doubleSided) {
            depthDesc.name =
                std::format("pipeline.depth_prepass{}", doubleSided ? "_double_sided" : "");
            depthDesc.cullMode = doubleSided ? VK_CULL_MODE_NONE : VK_CULL_MODE_BACK_BIT;
            depthPipelines[doubleSided] = gpu.createGraphicsPipeline(depthDesc, message);
            litOk = depthPipelines[doubleSided] != VK_NULL_HANDLE;
        }
    }
    if (depthModule != VK_NULL_HANDLE) {
        vkDestroyShaderModule(gpu.device.device, depthModule, nullptr);
    }
    vkDestroyShaderModule(gpu.device.device, module, nullptr);
    if (!litOk) {
        return fail(error, message);
    }
    // Task 11.1: the motion of the draws that move, over the camera motion (RG16F, the lit vertex
    // position, GREATER_OR_EQUAL without depth write)
    {
        const std::string velocityPath = "engine://shaders/velocity.spv";
        const std::optional<std::vector<uint8_t>> velocitySpirv =
            vfs->readFile(velocityPath, &readError);
        if (!velocitySpirv) {
            return fail(error, std::format("cannot load shader {}: {}", velocityPath, readError));
        }
        const VkShaderModule velocityModule = gpu.createShaderModule(
            velocitySpirv->data(), velocitySpirv->size(), "velocity.spv", message);
        if (velocityModule == VK_NULL_HANDLE) {
            return fail(error, message);
        }
        GpuGraphicsPipelineDesc velocityDesc = meshDesc;
        velocityDesc.vertex = velocityModule;
        velocityDesc.fragment = velocityModule;
        velocityDesc.vertexEntry = "vsVelocity";
        velocityDesc.fragmentEntry = "fsVelocity";
        velocityDesc.colorFormats = {MotionVectors::FORMAT};
        velocityDesc.blend = false;
        velocityDesc.depthTest = true;
        velocityDesc.depthWrite = false;
        velocityDesc.depthCompare = VK_COMPARE_OP_GREATER_OR_EQUAL;
        bool velocityOk = true;
        for (int doubleSided = 0; doubleSided < 2 && velocityOk; ++doubleSided) {
            velocityDesc.name =
                std::format("pipeline.velocity{}", doubleSided ? "_double_sided" : "");
            velocityDesc.cullMode = doubleSided ? VK_CULL_MODE_NONE : VK_CULL_MODE_BACK_BIT;
            velocityPipelines[doubleSided] = gpu.createGraphicsPipeline(velocityDesc, message);
            velocityOk = velocityPipelines[doubleSided] != VK_NULL_HANDLE;
        }
        vkDestroyShaderModule(gpu.device.device, velocityModule, nullptr);
        if (!velocityOk) {
            return fail(error, message);
        }
    }
    // Task 5.5: the shadow pass, casters depth-only into the cascade array (non-reversed depth:
    // cleared to 1, LESS; no culling, the bias lives in the lit shader)
    {
        const std::string shadowPath = "engine://shaders/shadow.spv";
        const std::optional<std::vector<uint8_t>> shadowSpirv =
            vfs->readFile(shadowPath, &readError);
        if (!shadowSpirv) {
            return fail(error, std::format("cannot load shader {}: {}", shadowPath, readError));
        }
        const VkShaderModule shadowModule =
            gpu.createShaderModule(shadowSpirv->data(), shadowSpirv->size(), "shadow.spv", message);
        if (shadowModule == VK_NULL_HANDLE) {
            return fail(error, message);
        }
        GpuGraphicsPipelineDesc shadowDesc;
        shadowDesc.name = "pipeline.shadow";
        shadowDesc.layout = quadLayout;
        shadowDesc.vertex = shadowModule;
        shadowDesc.fragment = shadowModule;
        shadowDesc.vertexEntry = "vsShadow";
        shadowDesc.fragmentEntry = "fsShadow";
        shadowDesc.depthFormat = DEPTH_VK_FORMAT;
        shadowDesc.depthTest = true;
        shadowDesc.depthWrite = true;
        shadowDesc.depthCompare = VK_COMPARE_OP_LESS;
        shadowDesc.cullMode = VK_CULL_MODE_NONE;
        shadowPipeline = gpu.createGraphicsPipeline(shadowDesc, message);
        vkDestroyShaderModule(gpu.device.device, shadowModule, nullptr);
        if (shadowPipeline == VK_NULL_HANDLE) {
            return fail(error, message);
        }
    }
    // Task 5.6: the inset that shows the shadow atlas (a full-screen triangle into a corner
    // viewport, no depth test)
    {
        const std::string viewPath = "engine://shaders/atlas_view.spv";
        const std::optional<std::vector<uint8_t>> viewSpirv = vfs->readFile(viewPath, &readError);
        if (!viewSpirv) {
            return fail(error, std::format("cannot load shader {}: {}", viewPath, readError));
        }
        const VkShaderModule viewModule =
            gpu.createShaderModule(viewSpirv->data(), viewSpirv->size(), "atlas_view.spv", message);
        if (viewModule == VK_NULL_HANDLE) {
            return fail(error, message);
        }
        GpuGraphicsPipelineDesc viewDesc = meshDesc;
        viewDesc.name = "pipeline.atlas_view";
        viewDesc.vertex = viewModule;
        viewDesc.fragment = viewModule;
        viewDesc.vertexEntry = "vsAtlasView";
        viewDesc.fragmentEntry = "fsAtlasView";
        viewDesc.blend = false;
        viewDesc.depthTest = false;
        viewDesc.depthWrite = false;
        viewDesc.cullMode = VK_CULL_MODE_NONE;
        atlasViewPipeline = gpu.createGraphicsPipeline(viewDesc, message);
        vkDestroyShaderModule(gpu.device.device, viewModule, nullptr);
        if (atlasViewPipeline == VK_NULL_HANDLE) {
            return fail(error, message);
        }
    }
    // Task 5.7: the sky background (a full-screen triangle at the far side, drawn first in the
    // scene pass, no depth test or write)
    {
        const std::string skyPath = "engine://shaders/sky.spv";
        const std::optional<std::vector<uint8_t>> skySpirv = vfs->readFile(skyPath, &readError);
        if (!skySpirv) {
            return fail(error, std::format("cannot load shader {}: {}", skyPath, readError));
        }
        const VkShaderModule skyModule =
            gpu.createShaderModule(skySpirv->data(), skySpirv->size(), "sky.spv", message);
        if (skyModule == VK_NULL_HANDLE) {
            return fail(error, message);
        }
        GpuGraphicsPipelineDesc skyDesc = meshDesc;
        skyDesc.name = "pipeline.sky";
        skyDesc.vertex = skyModule;
        skyDesc.fragment = skyModule;
        skyDesc.vertexEntry = "vsSky";
        skyDesc.fragmentEntry = "fsSky";
        skyDesc.blend = false;
        skyDesc.depthTest = false;
        skyDesc.depthWrite = false;
        skyDesc.cullMode = VK_CULL_MODE_NONE;
        skyPipeline = gpu.createGraphicsPipeline(skyDesc, message);
        vkDestroyShaderModule(gpu.device.device, skyModule, nullptr);
        if (skyPipeline == VK_NULL_HANDLE) {
            return fail(error, message);
        }
    }
    return !uiTarget() || createUiPipeline(error);
}

// Task 10.6: the pre-pass and the lit EQUAL pipelines with the task and mesh stages of
// meshlet_task.slang and meshlet_mesh.slang in place of the vertex stage; the fragment stages are
// the ones of the indexed path. Created on first use because render.meshlets is off by default.
bool Renderer::Impl::createMeshletPipelines(std::string *error) {
    STOK_PROFILE_ZONE("create meshlet pipelines");
    GpuDevice::Impl &gpu = gpuInternal(*device);
    std::string message;
    std::string readError;
    VkShaderModule modules[4] = {}; // task, mesh, lit fragment, depth fragment
    const char *const files[4] = {"meshlet_task.spv", "meshlet_mesh.spv", "pbr.spv", "depth.spv"};
    bool ok = true;
    for (int i = 0; i < 4 && ok; ++i) {
        const std::string path = std::format("engine://shaders/{}", files[i]);
        const std::optional<std::vector<uint8_t>> spirv = vfs->readFile(path, &readError);
        if (!spirv) {
            message = std::format("cannot load shader {}: {}", path, readError);
            ok = false;
        } else {
            modules[i] = gpu.createShaderModule(spirv->data(), spirv->size(), files[i], message);
            ok = modules[i] != VK_NULL_HANDLE;
        }
    }
    GpuGraphicsPipelineDesc desc;
    desc.layout = quadLayout;
    desc.task = modules[0];
    desc.mesh = modules[1];
    desc.fragment = modules[2];
    desc.fragmentEntry = "fsMainEqual";
    desc.colorFormats = {HDR_VK_FORMAT};
    desc.depthFormat = DEPTH_VK_FORMAT;
    desc.depthTest = true;
    desc.depthWrite = false;
    desc.depthCompare = VK_COMPARE_OP_EQUAL;
    desc.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    GpuGraphicsPipelineDesc depthDesc = desc;
    depthDesc.fragment = modules[3];
    depthDesc.fragmentEntry = "fsMain";
    depthDesc.colorFormats = {};
    depthDesc.depthWrite = true;
    depthDesc.depthCompare = VK_COMPARE_OP_GREATER;
    for (int doubleSided = 0; doubleSided < 2 && ok; ++doubleSided) {
        desc.name = std::format("pipeline.meshlet_pbr_equal{}", doubleSided ? "_double_sided" : "");
        desc.cullMode = doubleSided ? VK_CULL_MODE_NONE : VK_CULL_MODE_BACK_BIT;
        meshletEqualPipelines[doubleSided] = gpu.createGraphicsPipeline(desc, message);
        depthDesc.name =
            std::format("pipeline.meshlet_depth_prepass{}", doubleSided ? "_double_sided" : "");
        depthDesc.cullMode = desc.cullMode;
        meshletDepthPipelines[doubleSided] = gpu.createGraphicsPipeline(depthDesc, message);
        ok = meshletEqualPipelines[doubleSided] != VK_NULL_HANDLE &&
             meshletDepthPipelines[doubleSided] != VK_NULL_HANDLE;
    }
    for (const VkShaderModule module : modules) {
        if (module != VK_NULL_HANDLE) {
            vkDestroyShaderModule(gpu.device.device, module, nullptr);
        }
    }
    if (!ok) {
        return fail(error, message);
    }
    return true;
}

bool Renderer::Impl::createUiPipeline(std::string *error) {
    GpuDevice::Impl &gpu = gpuInternal(*device);
    const std::string path = "engine://shaders/ui.spv";
    std::string readError;
    const std::optional<std::vector<uint8_t>> spirv = vfs->readFile(path, &readError);
    if (!spirv) {
        return fail(error, std::format("cannot load shader {}: {}", path, readError));
    }
    std::string message;
    VkShaderModule module = gpu.createShaderModule(spirv->data(), spirv->size(), "ui.spv", message);
    if (module == VK_NULL_HANDLE) {
        return fail(error, message);
    }
    GpuGraphicsPipelineDesc desc;
    desc.name = "pipeline.ui";
    desc.layout = quadLayout; // the same two sets and a push constant range that is big enough
    desc.vertex = module;
    desc.fragment = module;
    desc.colorFormats = {VK_FORMAT_R8G8B8A8_UNORM};
    desc.cullMode = VK_CULL_MODE_NONE;
    desc.blend = true;
    uiPipeline = gpu.createGraphicsPipeline(desc, message);
    vkDestroyShaderModule(gpu.device.device, module, nullptr);
    if (uiPipeline == VK_NULL_HANDLE) {
        return fail(error, message);
    }
    return true;
}

bool Renderer::Impl::createDebugLinePipelines(std::string *error) {
    GpuDevice::Impl &gpu = gpuInternal(*device);
    const std::string path = "engine://shaders/debug_lines.spv";
    std::string readError;
    const std::optional<std::vector<uint8_t>> spirv = vfs->readFile(path, &readError);
    if (!spirv) {
        return fail(error, std::format("cannot load shader {}: {}", path, readError));
    }
    std::string message;
    VkShaderModule module =
        gpu.createShaderModule(spirv->data(), spirv->size(), "debug_lines.spv", message);
    if (module == VK_NULL_HANDLE) {
        return fail(error, message);
    }
    for (int overlay = 0; overlay < 2; ++overlay) {
        GpuGraphicsPipelineDesc desc;
        desc.name = overlay ? "pipeline.debug_lines_overlay" : "pipeline.debug_lines";
        desc.layout = quadLayout;
        desc.vertex = module;
        desc.fragment = module;
        desc.colorFormats = {HDR_VK_FORMAT};
        desc.topology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
        desc.cullMode = VK_CULL_MODE_NONE;
        desc.blend = true;
        desc.depthFormat = DEPTH_VK_FORMAT;
        desc.depthTest = overlay == 0;
        desc.depthWrite = false;
        desc.depthCompare =
            VK_COMPARE_OP_GREATER_OR_EQUAL; // reversed-Z; lines lying in a surface still show
        debugLinePipelines[overlay] = gpu.createGraphicsPipeline(desc, message);
        if (debugLinePipelines[overlay] == VK_NULL_HANDLE) {
            vkDestroyShaderModule(gpu.device.device, module, nullptr);
            return fail(error, message);
        }
    }
    vkDestroyShaderModule(gpu.device.device, module, nullptr);
    return true;
}

// Copies the view's debug lines into this frame slot's buffer (tested lines, then overlay lines).
uint64_t Renderer::Impl::uploadDebugLines(const RenderView &view) {
    STOK_PROFILE_ZONE("upload debug lines");
    GpuDevice::Impl &gpu = gpuInternal(*device);
    const size_t tested = view.debugLines.size() / 2 * 2; // whole lines only
    const size_t overlay = view.debugLinesOverlay.size() / 2 * 2;
    const uint64_t bytes = static_cast<uint64_t>(tested + overlay) * sizeof(DebugVertex);
    if (bytes == 0) {
        return 0;
    }
    DebugLineBuffer &buffer = debugLineBuffers[gpu.currentSlot];
    if (bytes > buffer.capacity) {
        if (!buffer.vertices.isNull()) {
            device->retireBuffer(
                buffer.vertices); // an earlier frame in flight may still read the old one
        }
        GpuBufferDesc desc;
        desc.size = std::max<uint64_t>(bytes * 2, 64 * 1024);
        desc.usage = GpuBufferUsage::DeviceAddress;
        desc.location = GpuMemoryLocation::Upload;
        desc.tag = GpuMemoryTag::Geometry;
        desc.name = std::format("debug_lines.{}", gpu.currentSlot);
        std::string error;
        buffer.vertices = device->createBuffer(desc, &error);
        STOK_VERIFY(!buffer.vertices.isNull(), "cannot create the debug line buffer: {}", error);
        buffer.capacity = desc.size;
    }
    auto *dst = static_cast<unsigned char *>(device->mappedData(buffer.vertices));
    std::memcpy(dst, view.debugLines.data(), tested * sizeof(DebugVertex));
    std::memcpy(dst + tested * sizeof(DebugVertex), view.debugLinesOverlay.data(),
                overlay * sizeof(DebugVertex));
    {
        std::lock_guard lock(gpu.resourceMutex);
        vmaFlushAllocation(gpu.allocator, gpu.buffers.get(buffer.vertices)->allocation, 0,
                           VK_WHOLE_SIZE);
    }
    debugLineBytes = static_cast<int64_t>(bytes);
    return device->bufferAddress(buffer.vertices);
}

// Samplers, descriptor layouts and pool, and the pipeline of shaders/textured.slang.
bool Renderer::Impl::createQuadPipeline(std::string *error) {
    GpuDevice::Impl &gpu = gpuInternal(*device);
    VkDevice vkDevice = gpu.device.device;
    auto layoutFor = [&](VkDescriptorType type, uint32_t count, VkDescriptorSetLayout *out) {
        VkDescriptorSetLayoutBinding binding{};
        binding.binding = 0;
        binding.descriptorType = type;
        binding.descriptorCount = count;
        binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        // the array may have unused slots, and slots are written while earlier frames are still in
        // flight
        const VkDescriptorBindingFlags bindingFlags =
            count > 1 ? (VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT |
                         VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT)
                      : 0;
        VkDescriptorSetLayoutBindingFlagsCreateInfo flags{
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
        flags.bindingCount = 1;
        flags.pBindingFlags = &bindingFlags;
        VkDescriptorSetLayoutCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        info.pNext = &flags;
        info.flags = count > 1 ? VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT : 0;
        info.bindingCount = 1;
        info.pBindings = &binding;
        return vkCreateDescriptorSetLayout(vkDevice, &info, nullptr, out) == VK_SUCCESS;
    };
    if (!layoutFor(VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, MAX_TEXTURES + FALLBACK_TEXTURES,
                   &textureSetLayout) ||
        !layoutFor(VK_DESCRIPTOR_TYPE_SAMPLER, 1, &samplerSetLayout)) {
        return fail(error, "cannot create the descriptor set layouts for textures");
    }

    // + 6 sampled images and 2 samplers and a set for the shadow maps and the environment maps
    // (Task 5.5, 5.6, 5.7)
    const VkDescriptorPoolSize poolSizes[] = {
        {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, MAX_TEXTURES + FALLBACK_TEXTURES + 11},
        {VK_DESCRIPTOR_TYPE_SAMPLER, SAMPLER_KIND_COUNT + 2}};
    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
    poolInfo.maxSets = 2 + SAMPLER_KIND_COUNT;
    poolInfo.poolSizeCount = 2;
    poolInfo.pPoolSizes = poolSizes;
    if (vkCreateDescriptorPool(vkDevice, &poolInfo, nullptr, &descriptorPool) != VK_SUCCESS) {
        return fail(error, "cannot create the descriptor pool for textures");
    }
    gpu.setObjectName(VK_OBJECT_TYPE_DESCRIPTOR_POOL, reinterpret_cast<uint64_t>(descriptorPool),
                      "renderer.descriptorPool");

    VkDescriptorSetAllocateInfo textureAllocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    textureAllocate.descriptorPool = descriptorPool;
    textureAllocate.descriptorSetCount = 1;
    textureAllocate.pSetLayouts = &textureSetLayout;
    if (vkAllocateDescriptorSets(vkDevice, &textureAllocate, &textureSet) != VK_SUCCESS) {
        return fail(error, "cannot allocate the bindless texture descriptor set");
    }
    gpu.setObjectName(VK_OBJECT_TYPE_DESCRIPTOR_SET, reinterpret_cast<uint64_t>(textureSet),
                      "renderer.textureTable");

    const float deviceMaxAnisotropy =
        gpu.device.physical_device.properties.limits.maxSamplerAnisotropy;
    const float anisotropy = std::min(static_cast<float>(maxAnisotropy), deviceMaxAnisotropy);
    static constexpr const char *SAMPLER_NAMES[SAMPLER_KIND_COUNT] = {
        "nearest", "linear_no_mips", "trilinear", "anisotropic", "linear_mip_nearest"};
    for (int kind = 0; kind < SAMPLER_KIND_COUNT; ++kind) {
        VkSamplerCreateInfo info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        info.magFilter = VK_FILTER_LINEAR;
        info.minFilter = VK_FILTER_LINEAR;
        info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        info.addressModeU = info.addressModeV = info.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        info.minLod = 0.0f;
        info.maxLod = VK_LOD_CLAMP_NONE;
        switch (static_cast<SamplerKind>(kind)) {
        case SamplerKind::Nearest:
            info.magFilter = info.minFilter = VK_FILTER_NEAREST;
            info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
            break;
        case SamplerKind::LinearNoMips:
            info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
            info.maxLod = 0.0f;
            break;
        case SamplerKind::Trilinear:
            break;
        case SamplerKind::Anisotropic:
            info.anisotropyEnable = anisotropy > 1.0f ? VK_TRUE : VK_FALSE;
            info.maxAnisotropy = std::max(anisotropy, 1.0f);
            break;
        case SamplerKind::LinearMipNearest:
            info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
            break;
        case SamplerKind::Count_:
            break;
        }
        if (vkCreateSampler(vkDevice, &info, nullptr, &samplers[kind]) != VK_SUCCESS) {
            return fail(error, std::format("cannot create the {} sampler", SAMPLER_NAMES[kind]));
        }
        gpu.setObjectName(VK_OBJECT_TYPE_SAMPLER, reinterpret_cast<uint64_t>(samplers[kind]),
                          std::string("sampler.") + SAMPLER_NAMES[kind]);

        VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        allocate.descriptorPool = descriptorPool;
        allocate.descriptorSetCount = 1;
        allocate.pSetLayouts = &samplerSetLayout;
        if (vkAllocateDescriptorSets(vkDevice, &allocate, &samplerSets[kind]) != VK_SUCCESS) {
            return fail(error, "cannot allocate a sampler descriptor set");
        }
        gpu.setObjectName(VK_OBJECT_TYPE_DESCRIPTOR_SET,
                          reinterpret_cast<uint64_t>(samplerSets[kind]),
                          std::string("renderer.samplerSet.") + SAMPLER_NAMES[kind]);
        VkDescriptorImageInfo imageInfo{};
        imageInfo.sampler = samplers[kind];
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = samplerSets[kind];
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
        write.pImageInfo = &imageInfo;
        vkUpdateDescriptorSets(vkDevice, 1, &write, 0, nullptr);
    }

    if (!createShadowResources(error)) {
        return false;
    }
    const VkDescriptorSetLayout setLayouts[] = {textureSetLayout, samplerSetLayout,
                                                shadowSetLayout};
    if (device->info().meshShaders) {
        pushStages |= VK_SHADER_STAGE_TASK_BIT_EXT | VK_SHADER_STAGE_MESH_BIT_EXT;
    }
    const VkPushConstantRange pushRange{pushStages, 0, PUSH_CONSTANT_BYTES};
    VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layoutInfo.setLayoutCount = 3;
    layoutInfo.pSetLayouts = setLayouts;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &pushRange;
    if (vkCreatePipelineLayout(vkDevice, &layoutInfo, nullptr, &quadLayout) != VK_SUCCESS) {
        return fail(error, "cannot create the textured quad pipeline layout");
    }

    const std::string path = "engine://shaders/textured.spv";
    std::string readError;
    const std::optional<std::vector<uint8_t>> spirv = vfs->readFile(path, &readError);
    if (!spirv) {
        return fail(error, std::format("cannot load shader {}: {}", path, readError));
    }
    std::string message;
    VkShaderModule module =
        gpu.createShaderModule(spirv->data(), spirv->size(), "textured.spv", message);
    if (module == VK_NULL_HANDLE) {
        return fail(error, message);
    }
    GpuGraphicsPipelineDesc desc;
    desc.name = "pipeline.textured";
    desc.layout = quadLayout;
    desc.vertex = module;
    desc.fragment = module;
    desc.colorFormats = {HDR_VK_FORMAT};
    desc.depthFormat = DEPTH_VK_FORMAT;
    desc.depthTest = true;
    desc.depthWrite = true;
    desc.cullMode = VK_CULL_MODE_NONE; // quads are two-sided
    quadPipeline = gpu.createGraphicsPipeline(desc, message);
    vkDestroyShaderModule(vkDevice, module, nullptr);
    if (quadPipeline == VK_NULL_HANDLE) {
        return fail(error, message);
    }
    return true;
}

bool Renderer::Impl::createShadowResources(std::string *error) {
    STOK_PROFILE_ZONE("create shadow resources");
    GpuDevice::Impl &gpu = gpuInternal(*device);
    VkDevice vkDevice = gpu.device.device;

    GpuImageDesc desc;
    desc.width = desc.height = shadowSize;
    desc.format = GpuFormat::Depth32Float;
    desc.usage = GpuImageUsage::DepthTarget | GpuImageUsage::Sampled;
    desc.tag = GpuMemoryTag::RenderTarget;
    desc.layers = MAX_SHADOW_CASCADES;
    desc.name = "renderer.shadow_cascades";
    shadowMap = device->createImage(desc, error);
    if (shadowMap.isNull()) {
        return false;
    }
    {
        std::lock_guard lock(gpu.resourceMutex);
        shadowImage = gpu.images.get(shadowMap)->image;
    }
    std::string message;
    GpuImageViewDesc viewDesc;
    viewDesc.kind = GpuViewKind::Image2DArray;
    viewDesc.layerCount = MAX_SHADOW_CASCADES;
    viewDesc.name = "renderer.shadow_cascades.array";
    shadowArrayView = gpu.createImageView(shadowMap, viewDesc, message);
    for (uint32_t layer = 0; layer < MAX_SHADOW_CASCADES && shadowArrayView != VK_NULL_HANDLE;
         ++layer) {
        GpuImageViewDesc layerDesc;
        layerDesc.baseLayer = layer;
        layerDesc.name = std::format("renderer.shadow_cascades.layer{}", layer);
        shadowLayerViews[layer] = gpu.createImageView(shadowMap, layerDesc, message);
        if (shadowLayerViews[layer] == VK_NULL_HANDLE) {
            shadowArrayView = VK_NULL_HANDLE; // stop; the cleanup below frees what exists
            break;
        }
    }
    if (shadowArrayView == VK_NULL_HANDLE) {
        return fail(error, message.empty() ? "cannot create the shadow map views" : message);
    }
    GpuSamplerDesc samplerDesc;
    samplerDesc.filter =
        VK_FILTER_LINEAR; // a bilinear comparison: the hardware filters the four comparison results
    samplerDesc.mipmap = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    samplerDesc.address = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerDesc.compare = true;
    samplerDesc.compareOp = VK_COMPARE_OP_LESS_OR_EQUAL; // lit when the fragment is not behind the
                                                         // stored depth (non-reversed depth)
    samplerDesc.name = "sampler.shadow";
    shadowSampler = gpu.createSampler(samplerDesc, message);
    if (shadowSampler == VK_NULL_HANDLE) {
        return fail(error, message);
    }

    // Task 5.6: the atlas, a plain 2D depth image with one view (attachment and sampled)
    {
        GpuImageDesc atlasDesc;
        atlasDesc.width = atlasDesc.height = atlasSize;
        atlasDesc.format = GpuFormat::Depth32Float;
        atlasDesc.usage = GpuImageUsage::DepthTarget | GpuImageUsage::Sampled;
        atlasDesc.tag = GpuMemoryTag::RenderTarget;
        atlasDesc.name = "renderer.shadow_atlas";
        atlasMap = device->createImage(atlasDesc, error);
        if (atlasMap.isNull()) {
            return false;
        }
        {
            std::lock_guard lock(gpu.resourceMutex);
            atlasImage = gpu.images.get(atlasMap)->image;
        }
        GpuImageViewDesc atlasViewDesc;
        atlasViewDesc.name = "renderer.shadow_atlas.view";
        atlasView = gpu.createImageView(atlasMap, atlasViewDesc, message);
        if (atlasView == VK_NULL_HANDLE) {
            return fail(error, message.empty() ? "cannot create the shadow atlas view" : message);
        }
    }

    // Task 5.7: the environment maps share the set (3 irradiance, 4 specular, 5 BRDF LUT, 6 their
    // sampler, 7 the environment cube for the sky)
    if (!environment.create(*device, *vfs, error)) {
        return false;
    }
    // Task 5.8: the post chain (its images are sized to the scene target)
    if (!post.create(*device, *vfs, error) || !post.resize(width, height, hdrView, error)) {
        return false;
    }
    // Task 7.8c: the compute pass that deforms skinned meshes
    if (!skinning.create(*device, *vfs, error)) {
        return false;
    }
    arena.create(*device);
    if (!culling.create(*device, *vfs, error)) {
        return false;
    }
    meshlets.create(*device);
    if (!hiz.create(*device, *vfs, error) ||
        !hiz.resize(sceneWidth, sceneHeight, depthView, error)) {
        return false;
    }
    culling.setPyramid(hiz.sampledView(), hiz.width(), hiz.height(), hiz.levels());
    if (!motion.create(*device, *vfs, error) ||
        !motion.resize(sceneWidth, sceneHeight, depthView, hdrView, error)) {
        return false;
    }
    if (!fx.create(*device, *vfs, error) ||
        !fx.resize(sceneWidth, sceneHeight, depthView, motion.view(), hdrView, error)) {
        return false;
    }
    if (!taa.create(*device, *vfs, error) || !createTaaTargets(error)) {
        return false;
    }
    if (!fsr.create(*device, *vfs, error)) { // Task 11.3
        return false;
    }
    if (!clusters.create(*device, *vfs, error)) { // Task 11.4
        return false;
    }
    if (!gtao.create(*device, *vfs, error) ||
        !gtao.resize(sceneWidth, sceneHeight, depthView, error)) { // Task 11.7
        return false;
    }
    const VkDescriptorSetLayoutBinding bindings[13] = {
        {0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {2, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {3, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {4, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {5, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {6, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {7, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {8, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT,
         nullptr}, // Task 11.7: the GTAO result
        {9, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT,
         nullptr}, // Task 11.8a: the reflection probe cube array (unbound until the first bake)
        {10, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT,
         nullptr}, // Task 11.8b: the SSR depth pyramid (unbound until the first traced frame)
        {11, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT,
         nullptr}, // ... and the colour history
        {12, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT,
         nullptr}, // Task 11.10: the integrated fog volume (unbound until the first fog frame)
    };
    // only bindings 9 to 12 may stay unwritten: the lit shader reads them only when
    // SceneGpu::probeInfo.x / ssrInfo.x / fogInfo.x is not 0
    VkDescriptorBindingFlags bindingFlags[13] = {};
    bindingFlags[9] = bindingFlags[10] = bindingFlags[11] = bindingFlags[12] =
        VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT;
    VkDescriptorSetLayoutBindingFlagsCreateInfo layoutFlags{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
    layoutFlags.bindingCount = 13;
    layoutFlags.pBindingFlags = bindingFlags;
    VkDescriptorSetLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    layoutInfo.pNext = &layoutFlags;
    layoutInfo.bindingCount = 13;
    layoutInfo.pBindings = bindings;
    if (vkCreateDescriptorSetLayout(vkDevice, &layoutInfo, nullptr, &shadowSetLayout) !=
        VK_SUCCESS) {
        return fail(error, "cannot create the shadow map descriptor set layout");
    }
    VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocate.descriptorPool = descriptorPool;
    allocate.descriptorSetCount = 1;
    allocate.pSetLayouts = &shadowSetLayout;
    if (vkAllocateDescriptorSets(vkDevice, &allocate, &shadowSet) != VK_SUCCESS) {
        return fail(error, "cannot allocate the shadow map descriptor set");
    }
    gpu.setObjectName(VK_OBJECT_TYPE_DESCRIPTOR_SET, reinterpret_cast<uint64_t>(shadowSet),
                      "renderer.shadowSet");
    VkDescriptorImageInfo imageInfo{};
    imageInfo.imageView = shadowArrayView;
    imageInfo.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    VkDescriptorImageInfo samplerInfo{};
    samplerInfo.sampler = shadowSampler;
    VkDescriptorImageInfo atlasInfo{};
    atlasInfo.imageView = atlasView;
    atlasInfo.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    const VkDescriptorImageInfo irradianceInfo{VK_NULL_HANDLE, environment.irradianceCube(),
                                               VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    const VkDescriptorImageInfo specularInfo{VK_NULL_HANDLE, environment.specularCube(),
                                             VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    const VkDescriptorImageInfo brdfInfo{VK_NULL_HANDLE, environment.brdfView(),
                                         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    const VkDescriptorImageInfo iblSamplerInfo{environment.sampler(), VK_NULL_HANDLE,
                                               VK_IMAGE_LAYOUT_UNDEFINED};
    const VkDescriptorImageInfo skyInfo{VK_NULL_HANDLE, environment.environmentCube(),
                                        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet writes[8];
    for (VkWriteDescriptorSet &write : writes) {
        write = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    }
    writes[0].dstSet = shadowSet;
    writes[0].dstBinding = 0;
    writes[0].descriptorCount = 1;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    writes[0].pImageInfo = &imageInfo;
    writes[1].dstSet = shadowSet;
    writes[1].dstBinding = 1;
    writes[1].descriptorCount = 1;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
    writes[1].pImageInfo = &samplerInfo;
    writes[2].dstSet = shadowSet;
    writes[2].dstBinding = 2;
    writes[2].descriptorCount = 1;
    writes[2].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    writes[2].pImageInfo = &atlasInfo;
    const VkDescriptorImageInfo *extraInfos[5] = {&irradianceInfo, &specularInfo, &brdfInfo,
                                                  &iblSamplerInfo, &skyInfo};
    const VkDescriptorType extraTypes[5] = {
        VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
        VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLER,
        VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE};
    for (uint32_t i = 0; i < 5; ++i) {
        writes[3 + i].dstSet = shadowSet;
        writes[3 + i].dstBinding = 3 + i;
        writes[3 + i].descriptorCount = 1;
        writes[3 + i].descriptorType = extraTypes[i];
        writes[3 + i].pImageInfo = extraInfos[i];
    }
    vkUpdateDescriptorSets(vkDevice, 8, writes, 0, nullptr);
    writeAoDescriptor();
    shadowState = atlasState = {};
    environmentState = irradianceState = specularState = brdfState = {};
    STOK_LOG_INFO(Render, "shadow atlas {} x {}, tiles of {} ({} tiles, {} MiB)", atlasSize,
                  atlasSize, atlasTile, (atlasSize / atlasTile) * (atlasSize / atlasTile),
                  static_cast<uint64_t>(atlasSize) * atlasSize * 4 / (1024 * 1024));
    STOK_LOG_INFO(Render, "shadow map {} x {} x {} cascades ({} MiB)", shadowSize, shadowSize,
                  MAX_SHADOW_CASCADES,
                  static_cast<uint64_t>(shadowSize) * shadowSize * 4 * MAX_SHADOW_CASCADES /
                      (1024 * 1024));
    return true;
}

void Renderer::Impl::destroyPipelines() {
    GpuDevice::Impl &gpu = gpuInternal(*device);
    if (shadowPipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(gpu.device.device, shadowPipeline, nullptr);
        shadowPipeline = VK_NULL_HANDLE;
    }
    if (atlasViewPipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(gpu.device.device, atlasViewPipeline, nullptr);
        atlasViewPipeline = VK_NULL_HANDLE;
    }
    if (skyPipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(gpu.device.device, skyPipeline, nullptr);
        skyPipeline = VK_NULL_HANDLE;
    }
    environment.destroy();
    post.destroy();
    skinning.destroy();
    meshlets.destroy();
    hiz.destroy();
    gtao.destroy();
    fog.destroy(); // Task 11.10
    ssr.destroy();
    probes.destroy(); // the GPU is idle here; the slots must be baked again
    for (Impl::ProbeSlot &slot : probeSlots) {
        slot = {};
    }
    taa.destroy();
    clusters.destroy();
    particles.destroy();
    fsr.destroy();
    fx.destroy();
    motion.destroy();
    culling.destroy();
    if (atlasView != VK_NULL_HANDLE) {
        vkDestroyImageView(gpu.device.device, atlasView, nullptr);
        atlasView = VK_NULL_HANDLE;
    }
    if (!atlasMap.isNull()) {
        device->destroyImage(atlasMap);
        atlasMap = {};
        atlasImage = VK_NULL_HANDLE;
    }
    if (shadowSampler != VK_NULL_HANDLE) {
        vkDestroySampler(gpu.device.device, shadowSampler, nullptr);
        shadowSampler = VK_NULL_HANDLE;
    }
    for (VkImageView &view : shadowLayerViews) {
        if (view != VK_NULL_HANDLE) {
            vkDestroyImageView(gpu.device.device, view, nullptr);
            view = VK_NULL_HANDLE;
        }
    }
    if (shadowArrayView != VK_NULL_HANDLE) {
        vkDestroyImageView(gpu.device.device, shadowArrayView, nullptr);
        shadowArrayView = VK_NULL_HANDLE;
    }
    if (shadowSetLayout != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(gpu.device.device, shadowSetLayout, nullptr);
        shadowSetLayout = VK_NULL_HANDLE;
    }
    if (!shadowMap.isNull()) {
        device->destroyImage(shadowMap);
        shadowMap = {};
        shadowImage = VK_NULL_HANDLE;
    }
    if (uiPipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(gpu.device.device, uiPipeline, nullptr);
        uiPipeline = VK_NULL_HANDLE;
    }
    for (VkPipeline &pipeline : velocityPipelines) {
        if (pipeline != VK_NULL_HANDLE) {
            vkDestroyPipeline(gpu.device.device, pipeline, nullptr);
            pipeline = VK_NULL_HANDLE;
        }
    }
    for (VkPipeline &pipeline : debugLinePipelines) {
        if (pipeline != VK_NULL_HANDLE) {
            vkDestroyPipeline(gpu.device.device, pipeline, nullptr);
            pipeline = VK_NULL_HANDLE;
        }
    }
    for (DebugLineBuffer &buffer : debugLineBuffers) {
        device->destroyBuffer(buffer.vertices);
        buffer = {};
    }
    if (quadPipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(gpu.device.device, quadPipeline, nullptr);
        quadPipeline = VK_NULL_HANDLE;
    }
    if (quadLayout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(gpu.device.device, quadLayout, nullptr);
        quadLayout = VK_NULL_HANDLE;
    }
    for (VkSampler &sampler : samplers) {
        if (sampler != VK_NULL_HANDLE) {
            vkDestroySampler(gpu.device.device, sampler, nullptr);
            sampler = VK_NULL_HANDLE;
        }
    }
    if (descriptorPool != VK_NULL_HANDLE) { // frees the sets in it
        vkDestroyDescriptorPool(gpu.device.device, descriptorPool, nullptr);
        descriptorPool = VK_NULL_HANDLE;
    }
    if (textureSetLayout != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(gpu.device.device, textureSetLayout, nullptr);
        textureSetLayout = VK_NULL_HANDLE;
    }
    if (samplerSetLayout != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(gpu.device.device, samplerSetLayout, nullptr);
        samplerSetLayout = VK_NULL_HANDLE;
    }
    if (trianglePipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(gpu.device.device, trianglePipeline, nullptr);
        trianglePipeline = VK_NULL_HANDLE;
    }
    if (meshPipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(gpu.device.device, meshPipeline, nullptr);
        meshPipeline = VK_NULL_HANDLE;
    }
    if (meshWireframePipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(gpu.device.device, meshWireframePipeline, nullptr);
        meshWireframePipeline = VK_NULL_HANDLE;
    }
    if (meshPipelineDoubleSided != VK_NULL_HANDLE) {
        vkDestroyPipeline(gpu.device.device, meshPipelineDoubleSided, nullptr);
        meshPipelineDoubleSided = VK_NULL_HANDLE;
    }
    for (VkPipeline(&row)[2] : litPipelines) {
        for (VkPipeline &pipeline : row) {
            if (pipeline != VK_NULL_HANDLE) {
                vkDestroyPipeline(gpu.device.device, pipeline, nullptr);
                pipeline = VK_NULL_HANDLE;
            }
        }
    }
    for (VkPipeline *group :
         {depthPipelines, litEqualPipelines, meshletDepthPipelines, meshletEqualPipelines}) {
        for (int doubleSided = 0; doubleSided < 2; ++doubleSided) {
            if (group[doubleSided] != VK_NULL_HANDLE) {
                vkDestroyPipeline(gpu.device.device, group[doubleSided], nullptr);
                group[doubleSided] = VK_NULL_HANDLE;
            }
        }
    }
    if (emptyLayout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(gpu.device.device, emptyLayout, nullptr);
        emptyLayout = VK_NULL_HANDLE;
    }
}

// Writes the cache back when this run taught it something (a pipeline that was not a cache hit), so
// a normal start-up that only hits the cache does not rewrite the file.
void Renderer::Impl::savePipelineCache() {
    if (vfs == nullptr) {
        return;
    }
    const GpuPipelineStats stats = device->pipelineStats();
    if (stats.created == 0 || (stats.cacheHits == stats.created && loadedCacheBytes != 0)) {
        return;
    }
    const std::vector<uint8_t> data = device->pipelineCacheData();
    std::string error;
    if (data.empty() ||
        !vfs->writeFile(PIPELINE_CACHE_PATH,
                        std::string_view(reinterpret_cast<const char *>(data.data()), data.size()),
                        &error)) {
        STOK_LOG_WARN(Render, "pipeline cache not saved: {}",
                      error.empty() ? "the driver returned no data" : error);
        return;
    }
    STOK_LOG_INFO(Render, "pipeline cache saved: {} bytes", data.size());
}

void Renderer::Impl::applyScale(const RenderView &view) {
    // Only the pictures that go through the post chain can be upscaled; the raw and unlit debug
    // views (entity ids, velocity ...) keep the full size
    float wanted = 1.0f;
    const DebugView debugView = view.debugView;
    if (post.created() && fsr.created() &&
        (debugView == DebugView::None || debugView == DebugView::ShadowAtlas ||
         debugView == DebugView::RenderScale)) {
        wanted = std::clamp(view.renderScale, 0.5f, 1.0f);
        if (wanted >= 0.999f) {
            wanted = 1.0f;
        }
    }
    scaleApplied = wanted;
    if (scaledSize(width, wanted) == sceneWidth && scaledSize(height, wanted) == sceneHeight) {
        return;
    }
    STOK_PROFILE_ZONE("resize scene");
    STOK_LOG_INFO(Render, "render scale {:.2f}: scene {}x{} -> {}x{} (output {}x{})", wanted,
                  sceneWidth, sceneHeight, scaledSize(width, wanted), scaledSize(height, wanted),
                  width, height);
    retireTarget();
    std::string error;
    STOK_VERIFY(createTarget(width, height, &error), "cannot resize the scene target: {}", error);
    ++scaleChanges;
}

void Renderer::Impl::retireTarget() {
    GpuDevice::Impl &gpu = gpuInternal(*device);
    const VkImageView oldHdrView = hdrView;
    const VkImageView oldDepthView = depthView;
    const VkImageView oldUiView = uiView;
    const VkImageView oldTargetView = targetView;
    VkDevice vkDevice = gpu.device.device;
    gpu.defer([vkDevice, oldHdrView, oldDepthView, oldUiView, oldTargetView] {
        vkDestroyImageView(vkDevice, oldHdrView, nullptr);
        vkDestroyImageView(vkDevice, oldDepthView, nullptr);
        vkDestroyImageView(vkDevice, oldTargetView, nullptr);
        if (oldUiView != VK_NULL_HANDLE) {
            vkDestroyImageView(vkDevice, oldUiView, nullptr);
        }
    });
    uiView = VK_NULL_HANDLE;
    targetView = VK_NULL_HANDLE;
    device->retireImage(target);
    device->retireImage(depth);
    device->retireImage(hdr);
    device->retireBuffer(readback);
    device->retireBuffer(hdrReadback);
    hdrView = VK_NULL_HANDLE;
    depthView = VK_NULL_HANDLE;
}

void Renderer::Impl::destroyTarget() {
    GpuDevice::Impl &gpu = gpuInternal(*device);
    if (hdrView != VK_NULL_HANDLE) {
        vkDestroyImageView(gpu.device.device, hdrView, nullptr);
        hdrView = VK_NULL_HANDLE;
    }
    if (depthView != VK_NULL_HANDLE) {
        vkDestroyImageView(gpu.device.device, depthView, nullptr);
        depthView = VK_NULL_HANDLE;
    }
    if (uiView != VK_NULL_HANDLE) {
        vkDestroyImageView(gpu.device.device, uiView, nullptr);
        uiView = VK_NULL_HANDLE;
    }
    if (targetView != VK_NULL_HANDLE) {
        vkDestroyImageView(gpu.device.device, targetView, nullptr);
        targetView = VK_NULL_HANDLE;
    }
    device->destroyImage(target);
    device->destroyImage(depth);
    device->destroyImage(hdr);
    device->destroyBuffer(readback);
    device->destroyBuffer(hdrReadback);
}

std::unique_ptr<Renderer> Renderer::create(GpuDevice &device, const RendererConfig &config,
                                           std::string *error) {
    STOK_PROFILE_ZONE("Renderer create");
    GpuDevice::Impl &gpu = gpuInternal(device);
    const uint32_t maxDimension = gpu.device.physical_device.properties.limits.maxImageDimension2D;
    if (config.width == 0 || config.height == 0 || config.width > maxDimension ||
        config.height > maxDimension) {
        fail(error, std::format("cannot create a {}x{} render target: the size must be between 1 "
                                "and {} on this GPU",
                                config.width, config.height, maxDimension));
        return nullptr;
    }

    auto impl = std::make_unique<Impl>();
    impl->device = &device;
    impl->vfs = config.vfs;
    impl->maxAnisotropy = config.maxAnisotropy;
    impl->uiEnabled = config.ui;
    impl->uiLayerEnabled = config.uiLayer;
    if (config.shadowMapSize < 256 || config.shadowMapSize > 8192 ||
        config.shadowMapSize > gpu.device.physical_device.properties.limits.maxImageDimension2D) {
        fail(error, std::format("cannot create the shadow maps: a size of {} is outside 256..8192 "
                                "(or past this GPU's limit)",
                                config.shadowMapSize));
        return nullptr;
    }
    impl->shadowSize = config.shadowMapSize;
    if (config.shadowAtlasSize < 256 || config.shadowAtlasSize > 8192 ||
        config.shadowAtlasSize > gpu.device.physical_device.properties.limits.maxImageDimension2D ||
        config.shadowAtlasTile < 64 || config.shadowAtlasTile > config.shadowAtlasSize ||
        config.shadowAtlasSize % config.shadowAtlasTile != 0) {
        fail(error,
             std::format("cannot create the shadow atlas: a size of {} with tiles of {} is not "
                         "valid (size 256..8192, tile 64.., size a multiple of the tile)",
                         config.shadowAtlasSize, config.shadowAtlasTile));
        return nullptr;
    }
    impl->atlasSize = config.shadowAtlasSize;
    impl->atlasTile = config.shadowAtlasTile;
    if ((config.ui || config.uiLayer) && config.vfs == nullptr) {
        fail(error, "RendererConfig::ui and RendererConfig::uiLayer need RendererConfig::vfs (the "
                    "UI shader is loaded from engine://)");
        return nullptr;
    }
    if (!impl->createTarget(config.width, config.height, error)) {
        return nullptr;
    }
    if (impl->vfs != nullptr && !impl->createPipelines(error)) {
        impl->destroyPipelines();
        impl->destroyTarget();
        return nullptr;
    }

    if (config.ui) {
        IMGUI_CHECKVERSION();
        impl->imgui = ImGui::CreateContext();
        ImGui::SetCurrentContext(impl->imgui);
        ImGuiIO &io = ImGui::GetIO();
        io.IniFilename = nullptr; // no imgui.ini next to the executable: window layouts are saved
                                  // by the editor itself
        io.LogFilename = nullptr;
        io.BackendRendererName = "stok_renderer";
        io.BackendFlags |=
            ImGuiBackendFlags_RendererHasVtxOffset | ImGuiBackendFlags_RendererHasTextures;
        applyUiTheme();
    }

    STOK_LOG_INFO(Render, "offscreen target {}x{} {}{}", config.width, config.height,
                  gpuFormatName(TARGET_FORMAT), config.ui ? ", UI overlay on" : "");
    std::unique_ptr<Renderer> renderer(new Renderer(std::move(impl)));
    renderer->impl_->owner = renderer.get();
    if (renderer->impl_->vfs != nullptr && !renderer->impl_->createFallbacks(error)) {
        return nullptr; // the destructor frees what was made
    }
    return renderer;
}

// Creates, updates and destroys the GPU textures ImGui asks for (the font atlas, in this build). An
// update rebuilds the whole texture: the atlas is small and changes rarely.
void Renderer::Impl::updateUiTextures(ImDrawData *data) {
    if (data->Textures == nullptr) {
        return;
    }
    for (ImTextureData *texture : *data->Textures) {
        auto handleOf = [](const ImTextureData *t) {
            return TextureHandle::fromRaw(reinterpret_cast<uint64_t>(t->BackendUserData));
        };
        if (texture->Status == ImTextureStatus_WantCreate ||
            texture->Status == ImTextureStatus_WantUpdates) {
            TextureData upload;
            upload.width = static_cast<uint32_t>(texture->Width);
            upload.height = static_cast<uint32_t>(texture->Height);
            upload.format =
                GpuFormat::Rgba8Unorm; // glyph coverage and colours are not sRGB-encoded
            upload.generateMips = false;
            const size_t count =
                static_cast<size_t>(texture->Width) * static_cast<size_t>(texture->Height);
            upload.pixels.resize(count * 4);
            if (texture->Format == ImTextureFormat_RGBA32) {
                std::memcpy(upload.pixels.data(), texture->GetPixels(), upload.pixels.size());
            } else { // Alpha8: white with the coverage in alpha
                const unsigned char *alpha =
                    static_cast<const unsigned char *>(texture->GetPixels());
                for (size_t i = 0; i < count; ++i) {
                    upload.pixels[i * 4 + 0] = upload.pixels[i * 4 + 1] = upload.pixels[i * 4 + 2] =
                        255;
                    upload.pixels[i * 4 + 3] = alpha[i];
                }
            }
            std::string error;
            const TextureHandle created =
                owner->createTexture(upload, std::format("ui.atlas{}", texture->UniqueID), &error);
            STOK_VERIFY(!created.isNull(), "cannot create the UI texture: {}", error);
            if (const TextureHandle old = handleOf(texture); !old.isNull()) {
                owner->destroyTexture(old);
            }
            texture->BackendUserData = reinterpret_cast<void *>(created.raw());
            texture->SetTexID(static_cast<ImTextureID>(textures.get(created)->slot) +
                              1); // 0 is ImTextureID_Invalid
            texture->SetStatus(ImTextureStatus_OK);
        } else if (texture->Status == ImTextureStatus_WantDestroy &&
                   texture->UnusedFrames >= static_cast<int>(GpuDevice::FRAMES_IN_FLIGHT)) {
            if (const TextureHandle old = handleOf(texture); !old.isNull()) {
                owner->destroyTexture(old);
            }
            texture->BackendUserData = nullptr;
            texture->SetTexID(ImTextureID_Invalid);
            texture->SetStatus(ImTextureStatus_Destroyed);
        }
    }
}

bool Renderer::Impl::prepareUi(const RenderView &view) {
    STOK_PROFILE_ZONE("ui");
    GpuDevice::Impl &gpu = gpuInternal(*device);
    ImGui::SetCurrentContext(imgui);
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2(static_cast<float>(width), static_cast<float>(height));
    io.DeltaTime = view.deltaSeconds > 0.0f ? view.deltaSeconds : 1.0f / 60.0f;
    if (view.uiInput != nullptr) {
        feedUiInput(*view.uiInput,
                    view.uiWindowWidth > 0
                        ? static_cast<float>(width) / static_cast<float>(view.uiWindowWidth)
                        : 1.0f);
    }
    {
        STOK_PROFILE_ZONE("ui build");
        ImGui::NewFrame();
        if (view.ui) {
            view.ui();
        }
        ImGui::Render();
    }
    ImDrawData *data = ImGui::GetDrawData();
    updateUiTextures(data);
    uiVertices = data->TotalVtxCount;
    uiData = nullptr;
    if (data->TotalVtxCount == 0 || data->TotalIdxCount == 0) {
        return false;
    }

    UiBuffers &buffers = uiBuffers[gpu.currentSlot];
    auto ensure = [&](GpuBufferHandle &buffer, uint64_t &capacity, uint64_t needed,
                      GpuBufferUsage usage, const char *what) {
        if (needed <= capacity) {
            return;
        }
        if (!buffer.isNull()) {
            device->retireBuffer(buffer); // an earlier frame in flight may still read the old one
        }
        GpuBufferDesc desc;
        desc.size = std::max<uint64_t>(needed * 2, 64 * 1024);
        desc.usage = usage;
        desc.location = GpuMemoryLocation::Upload;
        desc.tag = GpuMemoryTag::Geometry;
        desc.name = std::format("ui.{}.{}", what, gpu.currentSlot);
        std::string error;
        buffer = device->createBuffer(desc, &error);
        STOK_VERIFY(!buffer.isNull(), "cannot create the UI {} buffer: {}", what, error);
        capacity = desc.size;
    };
    ensure(buffers.vertices, buffers.vertexCapacity,
           static_cast<uint64_t>(data->TotalVtxCount) * sizeof(ImDrawVert),
           GpuBufferUsage::DeviceAddress, "vertices");
    ensure(buffers.indices, buffers.indexCapacity,
           static_cast<uint64_t>(data->TotalIdxCount) * sizeof(ImDrawIdx), GpuBufferUsage::Index,
           "indices");
    {
        STOK_PROFILE_ZONE("ui upload");
        auto *vertexDst = static_cast<unsigned char *>(device->mappedData(buffers.vertices));
        auto *indexDst = static_cast<unsigned char *>(device->mappedData(buffers.indices));
        for (int n = 0; n < data->CmdListsCount; ++n) {
            const ImDrawList *list = data->CmdLists[n];
            std::memcpy(vertexDst, list->VtxBuffer.Data,
                        static_cast<size_t>(list->VtxBuffer.Size) * sizeof(ImDrawVert));
            std::memcpy(indexDst, list->IdxBuffer.Data,
                        static_cast<size_t>(list->IdxBuffer.Size) * sizeof(ImDrawIdx));
            vertexDst += static_cast<size_t>(list->VtxBuffer.Size) * sizeof(ImDrawVert);
            indexDst += static_cast<size_t>(list->IdxBuffer.Size) * sizeof(ImDrawIdx);
        }
    }
    {
        std::lock_guard lock(gpu.resourceMutex);
        vmaFlushAllocation(gpu.allocator, gpu.buffers.get(buffers.vertices)->allocation, 0,
                           VK_WHOLE_SIZE);
        vmaFlushAllocation(gpu.allocator, gpu.buffers.get(buffers.indices)->allocation, 0,
                           VK_WHOLE_SIZE);
        uiIndexBuffer = gpu.buffers.get(buffers.indices)->buffer;
    }
    uiVertexAddress = device->bufferAddress(buffers.vertices);
    uiData = data;
    return true;
}

void Renderer::Impl::recordUi(VkCommandBuffer commands) {
    ImDrawData *data = uiData;
    const VkBuffer indexBuffer = uiIndexBuffer;
    const uint64_t vertexAddress = uiVertexAddress;

    VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    color.imageView = uiView;
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
    rendering.renderArea = {{0, 0}, {width, height}};
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachments = &color;
    vkCmdBeginRendering(commands, &rendering);
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, uiPipeline);
    const VkDescriptorSet sets[] = {textureSet,
                                    samplerSets[static_cast<int>(SamplerKind::LinearNoMips)]};
    vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, quadLayout, 0, 2, sets, 0,
                            nullptr);
    vkCmdBindIndexBuffer(commands, indexBuffer, 0, VK_INDEX_TYPE_UINT16);
    const VkViewport viewport{0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height),
                              0.0f, 1.0f};
    vkCmdSetViewport(commands, 0, 1, &viewport);

    UiPushConstants constants{};
    constants.scale[0] = 2.0f / data->DisplaySize.x;
    constants.scale[1] = 2.0f / data->DisplaySize.y;
    constants.translate[0] = -1.0f - data->DisplayPos.x * constants.scale[0];
    constants.translate[1] = -1.0f - data->DisplayPos.y * constants.scale[1];
    uint32_t vertexOffset = 0;
    uint32_t indexOffset = 0;
    for (int n = 0; n < data->CmdListsCount; ++n) {
        const ImDrawList *list = data->CmdLists[n];
        for (const ImDrawCmd &cmd : list->CmdBuffer) {
            STOK_VERIFY(cmd.UserCallback == nullptr, "UI draw callbacks are not supported");
            const float minX = std::max(cmd.ClipRect.x - data->DisplayPos.x, 0.0f);
            const float minY = std::max(cmd.ClipRect.y - data->DisplayPos.y, 0.0f);
            const float maxX =
                std::min(cmd.ClipRect.z - data->DisplayPos.x, static_cast<float>(width));
            const float maxY =
                std::min(cmd.ClipRect.w - data->DisplayPos.y, static_cast<float>(height));
            if (maxX <= minX || maxY <= minY) {
                continue;
            }
            const VkRect2D scissor{{static_cast<int32_t>(minX), static_cast<int32_t>(minY)},
                                   {static_cast<uint32_t>(maxX - minX + 0.999f),
                                    static_cast<uint32_t>(maxY - minY + 0.999f)}};
            vkCmdSetScissor(commands, 0, 1, &scissor);
            constants.vertices =
                vertexAddress +
                static_cast<uint64_t>(vertexOffset + cmd.VtxOffset) * sizeof(ImDrawVert);
            constants.textureIndex = static_cast<uint32_t>((cmd.GetTexID() & 0xFFFFFFFFull) - 1);
            constants.srgbTexture = static_cast<uint32_t>(cmd.GetTexID() >> 32) & 1u;
            vkCmdPushConstants(commands, quadLayout, pushStages, 0, sizeof(constants), &constants);
            vkCmdDrawIndexed(commands, cmd.ElemCount, 1, indexOffset + cmd.IdxOffset, 0, 0);
            ++drawCalls;
            ++uiDraws;
        }
        vertexOffset += static_cast<uint32_t>(list->VtxBuffer.Size);
        indexOffset += static_cast<uint32_t>(list->IdxBuffer.Size);
    }
    vkCmdEndRendering(commands);
}

bool Renderer::Impl::prepareUiLayer(const RenderView &view) {
    STOK_PROFILE_ZONE("ui_rml prepare");
    layerData = nullptr;
    layerVertices = 0;
    const UiLayer *layer = view.uiLayer;
    if (layer == nullptr || layer->vertices.empty() || layer->indices.empty() ||
        layer->batches.empty()) {
        return false;
    }
    GpuDevice::Impl &gpu = gpuInternal(*device);
    UiBuffers &buffers = layerBuffers[gpu.currentSlot];
    auto ensure = [&](GpuBufferHandle &buffer, uint64_t &capacity, uint64_t needed,
                      GpuBufferUsage usage, const char *what) {
        if (needed <= capacity) {
            return;
        }
        if (!buffer.isNull()) {
            device->retireBuffer(buffer); // an earlier frame in flight may still read the old one
        }
        GpuBufferDesc desc;
        desc.size = std::max<uint64_t>(needed * 2, 64 * 1024);
        desc.usage = usage;
        desc.location = GpuMemoryLocation::Upload;
        desc.tag = GpuMemoryTag::Geometry;
        desc.name = std::format("ui_rml.{}.{}", what, gpu.currentSlot);
        std::string error;
        buffer = device->createBuffer(desc, &error);
        STOK_VERIFY(!buffer.isNull(), "cannot create the UI layer {} buffer: {}", what, error);
        capacity = desc.size;
    };
    const uint64_t vertexBytes = layer->vertices.size() * sizeof(UiLayerVertex);
    const uint64_t indexBytes = layer->indices.size() * sizeof(uint32_t);
    ensure(buffers.vertices, buffers.vertexCapacity, vertexBytes, GpuBufferUsage::DeviceAddress,
           "vertices");
    ensure(buffers.indices, buffers.indexCapacity, indexBytes, GpuBufferUsage::Index, "indices");
    std::memcpy(device->mappedData(buffers.vertices), layer->vertices.data(), vertexBytes);
    std::memcpy(device->mappedData(buffers.indices), layer->indices.data(), indexBytes);
    {
        std::lock_guard lock(gpu.resourceMutex);
        vmaFlushAllocation(gpu.allocator, gpu.buffers.get(buffers.vertices)->allocation, 0,
                           VK_WHOLE_SIZE);
        vmaFlushAllocation(gpu.allocator, gpu.buffers.get(buffers.indices)->allocation, 0,
                           VK_WHOLE_SIZE);
        layerIndexBuffer = gpu.buffers.get(buffers.indices)->buffer;
    }
    layerVertexAddress = device->bufferAddress(buffers.vertices);
    layerVertices = static_cast<int64_t>(layer->vertices.size());
    layerData = layer;
    return true;
}

void Renderer::Impl::recordUiLayer(VkCommandBuffer commands) {
    const UiLayer &layer = *layerData;
    VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    color.imageView = uiView;
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
    rendering.renderArea = {{0, 0}, {width, height}};
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachments = &color;
    vkCmdBeginRendering(commands, &rendering);
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, uiPipeline);
    const VkDescriptorSet sets[] = {textureSet,
                                    samplerSets[static_cast<int>(SamplerKind::LinearNoMips)]};
    vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, quadLayout, 0, 2, sets, 0,
                            nullptr);
    vkCmdBindIndexBuffer(commands, layerIndexBuffer, 0, VK_INDEX_TYPE_UINT32);
    const VkViewport viewport{0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height),
                              0.0f, 1.0f};
    vkCmdSetViewport(commands, 0, 1, &viewport);

    UiPushConstants constants{};
    constants.scale[0] = 2.0f / static_cast<float>(width);
    constants.scale[1] = 2.0f / static_cast<float>(height);
    constants.translate[0] = -1.0f;
    constants.translate[1] = -1.0f;
    constants.vertices = layerVertexAddress;
    const uint64_t whiteId = owner->uiTextureId(fallbackWhite);
    const int32_t w = static_cast<int32_t>(width);
    const int32_t h = static_cast<int32_t>(height);
    for (const UiLayerBatch &batch : layer.batches) {
        if (batch.indexCount == 0 ||
            static_cast<uint64_t>(batch.firstIndex) + batch.indexCount > layer.indices.size()) {
            continue;
        }
        VkRect2D scissor{{0, 0}, {width, height}};
        if (batch.scissor) {
            const int32_t x0 = std::clamp(batch.scissorX, 0, w);
            const int32_t y0 = std::clamp(batch.scissorY, 0, h);
            const int32_t x1 = std::clamp(batch.scissorX + batch.scissorWidth, 0, w);
            const int32_t y1 = std::clamp(batch.scissorY + batch.scissorHeight, 0, h);
            if (x1 <= x0 || y1 <= y0) {
                continue;
            }
            scissor = {{x0, y0}, {static_cast<uint32_t>(x1 - x0), static_cast<uint32_t>(y1 - y0)}};
        }
        vkCmdSetScissor(commands, 0, 1, &scissor);
        uint64_t id = batch.texture.isNull() ? 0 : owner->uiTextureId(batch.texture);
        if (id == 0) {
            id = whiteId; // untextured, or a texture that is gone: white
        }
        constants.textureIndex = static_cast<uint32_t>((id & 0xFFFFFFFFull) - 1);
        constants.srgbTexture = static_cast<uint32_t>(id >> 32) & 1u;
        vkCmdPushConstants(commands, quadLayout, pushStages, 0, sizeof(constants), &constants);
        vkCmdDrawIndexed(commands, batch.indexCount, 1, batch.firstIndex, 0, 0);
        ++drawCalls;
        ++layerDraws;
    }
    vkCmdEndRendering(commands);
}

void Renderer::Impl::destroyUi() {
    for (UiBuffers &buffers : layerBuffers) {
        device->destroyBuffer(buffers.vertices);
        device->destroyBuffer(buffers.indices);
        buffers = {};
    }
    if (imgui == nullptr) {
        return;
    }
    ImGui::SetCurrentContext(imgui);
    for (UiBuffers &buffers : uiBuffers) {
        device->destroyBuffer(buffers.vertices);
        device->destroyBuffer(buffers.indices);
        buffers = {};
    }
    ImGui::DestroyContext(imgui);
    imgui = nullptr;
}

// Task 11.8a (decision 100): bakes the reflection probes of the list that are new or changed (see
// RenderReflectionProbe), at the start of a lit frame with a perspective camera. Every probe is six
// ordinary frames of this renderer (the lit pass with the sky, the lights and the shadows, without
// the probes, TAA, GTAO, particles, post chain and UI) into a square target, read back and
// prefiltered into the probe cube array; the target is restored to the window's size afterwards.
// The GPU is idle for the whole bake (outside the frame budget; stats
// render.reflection_probes.bakeMs).
void Renderer::bakeReflectionProbes(const RenderView &view) {
    Impl &im = *impl_;
    const size_t total =
        std::min<size_t>(view.list.reflectionProbes.size(), ReflectionProbes::MAX_PROBES);
    if (im.probeBaking || im.probeFailed || total == 0 || !view.probeBakeAllowed ||
        view.list.draws.empty() ||
        !(view.reflectionProbes || view.debugView == DebugView::Reflections) ||
        unlitDebugView(view.debugView) || im.vfs == nullptr) {
        return;
    }
    const float *vp = view.list.camera.viewProjection;
    if (!(std::abs(vp[3]) + std::abs(vp[7]) + std::abs(vp[11]) > 1e-6f)) {
        return;
    }
    // what a probe's picture depends on besides its own fields: the global environment (the sky and
    // the light it gives)
    uint64_t key = 1469598103934665603ull;
    const auto mix = [&key](const void *data, size_t bytes) {
        const auto *p = static_cast<const uint8_t *>(data);
        for (size_t i = 0; i < bytes; ++i) {
            key = (key ^ p[i]) * 1099511628211ull;
        }
    };
    const EnvironmentSettings &env = view.environment;
    const uint32_t mode = static_cast<uint32_t>(env.mode);
    const void *hdri = env.hdri.get();
    mix(&mode, sizeof(mode));
    mix(env.sunDirection, sizeof(env.sunDirection));
    mix(env.color, sizeof(env.color));
    mix(&hdri, sizeof(hdri));
    mix(&env.intensity, sizeof(env.intensity));
    std::vector<uint32_t> dirty;
    for (size_t i = 0; i < total; ++i) {
        const RenderReflectionProbe &probe = view.list.reflectionProbes[i];
        const Impl::ProbeSlot &slot = im.probeSlots[i];
        const uint32_t resolution =
            std::clamp(probe.resolution, ReflectionProbes::MIN_FACE, ReflectionProbes::MAX_FACE);
        const bool requested =
            im.probeRequestAll || std::find(im.probeRequested.begin(), im.probeRequested.end(),
                                            probe.id) != im.probeRequested.end();
        const bool moved = std::memcmp(slot.position, probe.position, sizeof(slot.position)) != 0;
        if (!slot.baked || slot.id != probe.id || slot.version != probe.version ||
            slot.resolution != resolution || slot.environmentKey != key || moved || requested) {
            dirty.push_back(static_cast<uint32_t>(i));
        }
    }
    if (dirty.empty()) {
        return;
    }
    STOK_PROFILE_ZONE("Renderer bakeReflectionProbes");
    im.probeRequestAll = false;
    im.probeRequested.clear();
    GpuDevice &device = *im.device;
    device.waitIdle();
    std::string error;
    if (!im.probes.ensure(device, *im.vfs, &error)) {
        STOK_LOG_ERROR(ProbesLog, "the reflection probes are off: {}", error);
        im.probeFailed = true;
        return;
    }
    im.probeBaking = true;
    const uint32_t outputWidth = im.width;
    const uint32_t outputHeight = im.height;
    // the six look directions and up vectors of the cube faces (+X -X +Y -Y +Z -Z)
    const glm::vec3 forwards[6] = {{1, 0, 0},  {-1, 0, 0}, {0, 1, 0},
                                   {0, -1, 0}, {0, 0, 1},  {0, 0, -1}};
    const glm::vec3 ups[6] = {{0, 1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {0, 1, 0}, {0, 1, 0}};
    for (const uint32_t index : dirty) {
        const auto start = std::chrono::steady_clock::now();
        const RenderReflectionProbe &probe = view.list.reflectionProbes[index];
        const uint32_t resolution =
            std::clamp(probe.resolution, ReflectionProbes::MIN_FACE, ReflectionProbes::MAX_FACE);
        im.retireTarget();
        if (!im.createTarget(resolution, resolution, &error)) {
            STOK_LOG_ERROR(ProbesLog, "cannot make the {0}x{0} bake target: {1}", resolution,
                           error);
            im.probeFailed = true;
            break;
        }
        const glm::vec3 eye(probe.position[0], probe.position[1], probe.position[2]);
        const float farPlane = std::max(
            2.0f * glm::length(glm::vec3(probe.extents[0], probe.extents[1], probe.extents[2])),
            20.0f);
        const glm::mat4 projection = makePerspective(glm::radians(90.0f), 1.0f, 0.05f, farPlane);
        std::vector<float> faces[6];
        bool ok = true;
        for (int face = 0; face < 6 && ok; ++face) {
            const glm::mat4 viewProjection =
                projection * makeLookAt(eye, eye + forwards[face], ups[face]);
            RenderView bake = view;
            std::memcpy(bake.list.camera.viewProjection, &viewProjection[0][0], sizeof(float) * 16);
            std::memcpy(bake.list.camera.previousViewProjection, &viewProjection[0][0],
                        sizeof(float) * 16);
            std::copy(probe.position, probe.position + 3, bake.list.camera.position);
            bake.list.owner = 0;
            bake.list.particles = {};
            bake.list.reflectionProbes = {};
            bake.reflectionProbes = false;
            bake.probeBakeAllowed = false;
            bake.debugView = DebugView::None;
            bake.offscreen = true;
            bake.exposure = 1.0f; // the picture is the radiance; the frame that reflects it applies
                                  // its own exposure
            bake.post.enabled = false;
            bake.taa = bake.jitter = bake.motionVectors = bake.gtao = bake.particles = bake.ssr =
                false;
            bake.renderScale = 1.0f;
            bake.sharpness = 0.0f;
            bake.resetHistory = false;
            bake.occlusion = false;
            bake.quads = {};
            bake.debugLines = {};
            bake.debugLinesOverlay = {};
            bake.ui = nullptr;
            bake.uiInput = nullptr;
            bake.uiLayer = nullptr;
            renderFrame(bake, true);
            ok = readLastHdrCapture(&faces[face], &error);
        }
        // back to the window's size, whatever happened
        im.retireTarget();
        STOK_VERIFY(im.createTarget(outputWidth, outputHeight, &error),
                    "cannot restore the render target after a probe bake: {}", error);
        if (!ok) {
            STOK_LOG_ERROR(ProbesLog, "probe {} was not baked: {}", probe.id, error);
            im.probeFailed = true;
            break;
        }
        device.waitIdle();
        const std::vector<float> *pointers[6] = {&faces[0], &faces[1], &faces[2],
                                                 &faces[3], &faces[4], &faces[5]};
        if (!im.probes.bake(index, resolution, pointers, &error)) {
            STOK_LOG_ERROR(ProbesLog, "probe {} was not baked: {}", probe.id, error);
            im.probeFailed = true;
            break;
        }
        im.writeProbeDescriptor();
        Impl::ProbeSlot &slot = im.probeSlots[index];
        slot.baked = true;
        slot.id = probe.id;
        slot.version = probe.version;
        slot.resolution = resolution;
        std::copy(probe.position, probe.position + 3, slot.position);
        slot.environmentKey = key;
        const double ms =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
                .count();
        im.probeBakeMsLast = ms;
        im.probeBakeMsTotal += ms;
        ++im.probeBakes;
        STOK_LOG_INFO(ProbesLog, "probe {} baked at {}x{} in {:.1f} ms", probe.id, resolution,
                      resolution, ms);
    }
    im.probeBaking = false;
}

void Renderer::renderFrame(const RenderView &view, bool captureForReadback) {
    impl_->lightsSubmitted += static_cast<int64_t>(view.list.lights.size());
    STOK_PROFILE_ZONE("Renderer renderFrame");
    GpuDevice &device = *impl_->device;
    impl_->pipelinesAtFrameStart = device.pipelineStats().created;
    bakeReflectionProbes(view);
    device.beginFrame();
    GpuDevice::Impl &gpu = gpuInternal(device);
    const VkCommandBuffer commands = gpu.frames[gpu.currentSlot].commands;

    // With a window: take the swapchain image first (this also rebuilds the swapchain after a
    // resize), and make the target the size of the window. No image (minimized) means the frame is
    // still drawn, but not shown.
    bool presenting = false;
    if (!view.offscreen && device.hasSwapchain() && device.acquireSwapchainImage()) {
        presenting = true;
        const GpuSwapchainInfo swapchain = device.swapchainInfo();
        if (swapchain.width != impl_->width || swapchain.height != impl_->height) {
            STOK_PROFILE_ZONE("resize target");
            STOK_LOG_INFO(Render, "target {}x{} -> {}x{}", impl_->width, impl_->height,
                          swapchain.width, swapchain.height);
            impl_->retireTarget();
            std::string error;
            STOK_VERIFY(impl_->createTarget(swapchain.width, swapchain.height, &error),
                        "cannot resize the render target: {}", error);
            ++impl_->resizes;
        }
    }

    impl_->applyScale(view); // Task 11.3
    impl_->prepareDraws(view);

    // Task 5.8: the post chain runs for a lit view that asks for it; otherwise the tonemap pass (or
    // the blit) only clamps and encodes
    const bool hasPost = impl_->post.created();
    Post::Params postParams;
    impl_->postThisFrame =
        hasPost && view.post.enabled && impl_->litThisFrame && !rawDebugView(view.debugView);
    if (impl_->postThisFrame) {
        postParams.exposure = std::exp2(view.post.exposureEv);
        postParams.bloomStrength = std::clamp(view.post.bloomStrength, 0.0f, 1.0f);
        postParams.bloom = postParams.bloomStrength > 0.0f;
        postParams.autoExposure = view.post.autoExposure;
        postParams.deltaSeconds = std::max(view.post.deltaSeconds, 0.0f);
        postParams.adaptationSpeed = std::max(view.post.adaptationSpeed, 0.0f);
        postParams.tonemap = static_cast<uint32_t>(view.post.tonemap);
        postParams.grading = view.post.grading;
        if (postParams.grading.enabled) {
            std::string lutError;
            if (!impl_->post.setLut(postParams.grading.lut, &lutError)) {
                STOK_LOG_WARN(Render, "grading LUT refused: {}", lutError);
                postParams.grading.lut = nullptr;
            }
        }
    }
    impl_->postParams = postParams;
    const bool postCompute = impl_->postThisFrame && (postParams.bloom || postParams.autoExposure);

    const bool prepass = impl_->prepassThisFrame;
    const Impl::FrameData &meshFrame = impl_->frameData[gpu.currentSlot];
    const bool capturing = captureForReadback;
    const bool hasUi = impl_->imgui != nullptr;
    const bool hasLayer = impl_->uiLayerEnabled;

    // Task 5.4b: this frame as a render graph. The passes below only say what they touch; the
    // planner works out every barrier and layout change (decision 029). The long-lived images carry
    // their state from frame to frame.
    RenderGraph &graph = impl_->graph;
    graph.clear();
    GraphResources resources;
    const RgResource depthRes = graph.importImage("depth", impl_->depthState);
    const RgResource hdrRes = graph.importImage("hdr", impl_->hdrState);
    const RgResource targetRes = graph.importImage("target", impl_->targetState);
    resources.set(depthRes, impl_->depthImage, VK_NULL_HANDLE, VK_IMAGE_ASPECT_DEPTH_BIT);
    resources.set(hdrRes, impl_->hdrImage, VK_NULL_HANDLE, VK_IMAGE_ASPECT_COLOR_BIT);
    resources.set(targetRes, impl_->image, VK_NULL_HANDLE, VK_IMAGE_ASPECT_COLOR_BIT);
    const RgResource shadowRes = graph.importImage("shadow_cascades", impl_->shadowState);
    resources.set(shadowRes, impl_->shadowImage, VK_NULL_HANDLE, VK_IMAGE_ASPECT_DEPTH_BIT,
                  MAX_SHADOW_CASCADES);
    RgResource readbackRes = RG_NO_RESOURCE;
    RgResource hdrReadbackRes = RG_NO_RESOURCE;
    RgResource swapchainRes = RG_NO_RESOURCE;
    if (capturing) {
        readbackRes = graph.importBuffer("readback", impl_->readbackState, RgAccess::HostRead);
        hdrReadbackRes =
            graph.importBuffer("hdr_readback", impl_->hdrReadbackState, RgAccess::HostRead);
        resources.set(readbackRes, VK_NULL_HANDLE, impl_->readbackBuffer,
                      VK_IMAGE_ASPECT_COLOR_BIT);
        resources.set(hdrReadbackRes, VK_NULL_HANDLE, impl_->hdrReadbackBuffer,
                      VK_IMAGE_ASPECT_COLOR_BIT);
    }
    VkImage swapchainImage = VK_NULL_HANDLE;
    if (presenting) {
        GpuSwapchain &swapchain = *gpu.swapchain;
        swapchainImage = swapchain.images[swapchain.imageIndex];
        RgState acquired; // the submit waits for the acquired image before any command
        acquired.reads = rgBit(RgAccess::ExternalWait);
        swapchainRes = graph.importImage("swapchain", acquired, RgAccess::Present);
        resources.set(swapchainRes, swapchainImage, VK_NULL_HANDLE, VK_IMAGE_ASPECT_COLOR_BIT);
    }

    const RgResource atlasRes = graph.importImage("shadow_atlas", impl_->atlasState);
    resources.set(atlasRes, impl_->atlasImage, VK_NULL_HANDLE, VK_IMAGE_ASPECT_DEPTH_BIT);
    // Task 5.7: the environment maps are long-lived (they keep their state), baked by the `ibl`
    // pass only when the settings changed
    const Environment &environmentMaps = impl_->environment;
    const RgResource environmentRes = graph.importImage("ibl_environment", impl_->environmentState);
    const RgResource irradianceRes = graph.importImage("ibl_irradiance", impl_->irradianceState);
    const RgResource specularRes = graph.importImage("ibl_specular", impl_->specularState);
    const RgResource brdfRes = graph.importImage("ibl_brdf", impl_->brdfState);
    resources.set(environmentRes, environmentMaps.environmentImage(), VK_NULL_HANDLE,
                  VK_IMAGE_ASPECT_COLOR_BIT, 6, Environment::ENV_MIPS);
    resources.set(irradianceRes, environmentMaps.irradianceImage(), VK_NULL_HANDLE,
                  VK_IMAGE_ASPECT_COLOR_BIT, 6, 1);
    resources.set(specularRes, environmentMaps.specularImage(), VK_NULL_HANDLE,
                  VK_IMAGE_ASPECT_COLOR_BIT, 6, Environment::SPECULAR_MIPS);
    resources.set(brdfRes, environmentMaps.brdfImage(), VK_NULL_HANDLE, VK_IMAGE_ASPECT_COLOR_BIT,
                  1, 1);
    RgResource bloomRes = RG_NO_RESOURCE;
    RgResource histogramRes = RG_NO_RESOURCE;
    RgResource exposureRes = RG_NO_RESOURCE;
    if (hasPost) {
        bloomRes = graph.importImage("post_bloom", impl_->bloomState);
        histogramRes = graph.importImage("post_histogram", impl_->histogramState);
        exposureRes = graph.importImage("post_exposure", impl_->exposureState);
        resources.set(bloomRes, impl_->post.bloomImage(), VK_NULL_HANDLE, VK_IMAGE_ASPECT_COLOR_BIT,
                      1, impl_->post.bloomLevels());
        resources.set(histogramRes, impl_->post.histogramImage(), VK_NULL_HANDLE,
                      VK_IMAGE_ASPECT_COLOR_BIT);
        resources.set(exposureRes, impl_->post.exposureImage(), VK_NULL_HANDLE,
                      VK_IMAGE_ASPECT_COLOR_BIT);
    }
    // Task 7.8c: the skinning pre-pass writes the deformed vertices the later passes pull from (its
    // barrier is recorded by Skinning::record)
    const bool skins = impl_->skinning.any();
    const RgPass skinPass = skins ? graph.addPass("skin", true) : 0;
    // Task 10.3b: the culling pass builds the indirect draw lists of the depth pre-pass and the lit
    // pass (its barriers are recorded by GpuCulling::record)
    const bool gpuCulls = impl_->gpuCullThisFrame;
    const RgPass cullPass = gpuCulls ? graph.addPass("cull", true) : 0;
    const bool iblRuns = impl_->iblThisFrame;
    const RgPass iblPass = iblRuns ? graph.addPass("ibl", true) : 0;
    if (iblRuns) {
        graph.use(iblPass, environmentRes, RgAccess::StorageWrite);
        graph.use(iblPass, irradianceRes, RgAccess::StorageWrite);
        graph.use(iblPass, specularRes, RgAccess::StorageWrite);
        graph.use(iblPass, brdfRes, RgAccess::StorageWrite);
    }
    const bool shadows = impl_->shadowsThisFrame;
    const RgPass shadowPass = shadows ? graph.addPass("shadow", true) : 0;
    if (shadows) {
        graph.use(shadowPass, shadowRes, RgAccess::DepthTarget,
                  true); // every cascade is cleared and redrawn each frame
    }
    const bool atlasPassRuns = impl_->atlasThisFrame;
    const RgPass atlasPass = atlasPassRuns ? graph.addPass("shadow_atlas", true) : 0;
    if (atlasPassRuns) {
        graph.use(atlasPass, atlasRes, RgAccess::DepthTarget,
                  true); // all tiles are cleared and redrawn each frame
    }
    const bool showAtlas = (view.shadow.showAtlas || view.debugView == DebugView::ShadowAtlas) &&
                           impl_->atlasViewPipeline != VK_NULL_HANDLE;
    const RgPass prepassPass = prepass ? graph.addPass("depth_prepass", true) : 0;
    if (prepass) {
        graph.use(prepassPass, depthRes, RgAccess::DepthTarget, true);
    }
    // Task 10.4: occlusion culling. The first pre-pass drew what was visible last frame; the
    // pyramid of its depth hides the rest of the frustum's instances (compute), and the second
    // pre-pass adds what survives
    const bool occludes = gpuCulls && impl_->occlusionThisFrame && prepass;
    const RgPass hizPass = occludes ? graph.addPass("hiz", true) : 0;
    const RgPass occludePass = occludes ? graph.addPass("cull_occlude", true) : 0;
    const RgPass prepass2Pass = occludes ? graph.addPass("depth_prepass2", true) : 0;
    if (occludes) {
        graph.use(hizPass, depthRes, RgAccess::SampledRead);
        graph.use(prepass2Pass, depthRes, RgAccess::DepthTarget);
    }
    // Task 11.4: the lists of lights per cluster, built before the lit pass reads them (the pass
    // records its own buffer barrier)
    const bool clusterRuns = impl_->clustersThisFrame;
    const RgPass clusterPass = clusterRuns ? graph.addPass("light_clusters", true) : 0;
    // Task 11.10: the fog volume (compute): the scatter pass reads the cascades, the irradiance map
    // and the cluster lists (its own barrier), the integration writes the volume the scene pass
    // samples
    RgResource fogRes = RG_NO_RESOURCE;
    const bool fogRuns = impl_->fogThisFrame && impl_->fog.created() && clusterRuns;
    if (fogRuns) {
        fogRes = graph.importImage("fog", impl_->fogState);
        resources.set(fogRes, impl_->fog.integratedImage(), VK_NULL_HANDLE,
                      VK_IMAGE_ASPECT_COLOR_BIT, Fog::DEPTH, 1);
    }
    const RgPass fogScatterPass = fogRuns ? graph.addPass("fog_scatter", true) : 0;
    const RgPass fogIntegratePass = fogRuns ? graph.addPass("fog_integrate", true) : 0;
    if (fogRuns) {
        graph.use(fogScatterPass, shadowRes, RgAccess::SampledRead);
        graph.use(fogScatterPass, irradianceRes, RgAccess::SampledRead);
        graph.use(fogIntegratePass, fogRes, RgAccess::StorageWrite, true); // every voxel is written
    }
    // Task 11.6: the particle simulation (compute, its buffers are its own) runs before the scene;
    // the billboards draw into the scene target after it
    const bool particlesRun = impl_->particlesThisFrame;
    const RgPass particleSimPass = particlesRun ? graph.addPass("particles_sim", true) : 0;
    // Task 11.7: GTAO (three compute dispatches) between the pre-pass and the scene pass. The scene
    // pass binds the result whenever it is lit; a frame without the pass just moves the image to
    // the read layout (the shader does not sample it: SceneGpu::gtaoInfo.x is 0)
    RgResource aoRes = RG_NO_RESOURCE;
    if (impl_->litThisFrame && impl_->gtao.created()) {
        aoRes = graph.importImage("gtao", impl_->aoState);
        resources.set(aoRes, impl_->gtao.resultImage(), VK_NULL_HANDLE, VK_IMAGE_ASPECT_COLOR_BIT);
    }
    const bool gtaoRuns = impl_->gtaoThisFrame && aoRes != RG_NO_RESOURCE && prepass;
    const RgPass gtaoPass = gtaoRuns ? graph.addPass("gtao", true) : 0;
    if (gtaoRuns) {
        graph.use(gtaoPass, depthRes, RgAccess::SampledRead);
        graph.use(gtaoPass, aoRes, RgAccess::StorageWrite, true); // every pixel is written
    }
    // Task 11.8b: the max depth pyramid the lit shader's rays read (after a resize without tracing
    // it only puts the images into their layout)
    const bool ssrHizRuns = impl_->litThisFrame && prepass && impl_->ssr.created() &&
                            (impl_->ssrThisFrame || impl_->ssr.needsInit());
    const RgPass ssrHizPass = ssrHizRuns ? graph.addPass("ssr_hiz", true) : 0;
    if (ssrHizRuns) {
        graph.use(ssrHizPass, depthRes, RgAccess::SampledRead);
    }
    const RgPass scenePass = graph.addPass("scene", true);
    graph.use(
        scenePass, hdrRes, RgAccess::ColorTarget,
        true); // cleared: the other slot's blit may still be reading it, the data is not needed
    graph.use(scenePass, depthRes, RgAccess::DepthTarget, !prepass);
    if (aoRes != RG_NO_RESOURCE) {
        graph.use(scenePass, aoRes, RgAccess::SampledRead);
    }
    if (fogRuns) {
        graph.use(scenePass, fogRes, RgAccess::SampledRead);
    }
    if (impl_->litThisFrame) {
        graph.use(scenePass, shadowRes,
                  RgAccess::SampledRead); // the lit shader reads the cascades (never-written ones
                                          // are not sampled: no light uses them)
    }
    if (impl_->litThisFrame || showAtlas) {
        graph.use(scenePass, atlasRes,
                  RgAccess::SampledRead); // ... and the atlas tiles (the inset shows all of it)
    }
    if (impl_->litThisFrame) {
        graph.use(scenePass, environmentRes,
                  RgAccess::SampledRead); // ... and the environment maps (the sky draws the cube,
                                          // the shader the other three)
        graph.use(scenePass, irradianceRes, RgAccess::SampledRead);
        graph.use(scenePass, specularRes, RgAccess::SampledRead);
        graph.use(scenePass, brdfRes, RgAccess::SampledRead);
    }
    const RgPass particlesPass = particlesRun ? graph.addPass("particles", true) : 0;
    if (particlesRun) {
        graph.use(particlesPass, hdrRes, RgAccess::ColorTarget);
        graph.use(particlesPass, depthRes,
                  RgAccess::SampledRead); // the soft fade reads the opaque depth
    }
    // Task 11.8b: the scene target (opaque draws and particles, before TAA) becomes the colour the
    // next frame's rays reflect
    const bool ssrHistoryRuns = impl_->ssrThisFrame && impl_->ssr.created();
    const RgPass ssrHistoryPass = ssrHistoryRuns ? graph.addPass("ssr_history", true) : 0;
    if (ssrHistoryRuns) {
        graph.use(ssrHistoryPass, hdrRes, RgAccess::SampledRead);
    }
    // Task 11.1: the motion vectors (camera motion from the depth, then the draws that move over
    // it) and their debug view
    const bool motionRuns = impl_->motionThisFrame;
    const bool motionObjects = motionRuns && !impl_->movingDraws.empty();
    const bool velocityView = motionRuns && view.debugView == DebugView::Velocity;
    RgResource velocityRes = RG_NO_RESOURCE;
    if (motionRuns) {
        velocityRes = graph.importImage("velocity", impl_->velocityState);
        resources.set(velocityRes, impl_->motion.image(), VK_NULL_HANDLE,
                      VK_IMAGE_ASPECT_COLOR_BIT);
    }
    const RgPass velocityPass = motionRuns ? graph.addPass("velocity", true) : 0;
    const RgPass velocityObjectsPass = motionObjects ? graph.addPass("velocity_objects", true) : 0;
    const RgPass velocityViewPass = velocityView ? graph.addPass("velocity_view", true) : 0;
    if (motionRuns) {
        graph.use(velocityPass, depthRes, RgAccess::SampledRead);
        graph.use(velocityPass, velocityRes, RgAccess::StorageWrite,
                  true); // every pixel is written
    }
    if (motionObjects) {
        graph.use(velocityObjectsPass, velocityRes, RgAccess::ColorTarget);
        graph.use(velocityObjectsPass, depthRes, RgAccess::DepthTarget); // tested, not written
    }
    if (velocityView) {
        graph.use(velocityViewPass, velocityRes, RgAccess::StorageWrite);
        graph.use(velocityViewPass, hdrRes, RgAccess::StorageWrite);
    }
    // Task 13.2b: depth of field, then motion blur, on the scene target before TAA
    const bool dofRuns = impl_->dofThisFrame;
    const bool blurRuns = impl_->motionBlurThisFrame && motionRuns;
    const RgPass dofPass = dofRuns ? graph.addPass("dof", true) : 0;
    const RgPass blurPass = blurRuns ? graph.addPass("motion_blur", true) : 0;
    if (dofRuns) {
        graph.use(dofPass, depthRes, RgAccess::SampledRead);
        graph.use(dofPass, hdrRes, RgAccess::StorageWrite);
    }
    if (blurRuns) {
        graph.use(blurPass, depthRes, RgAccess::SampledRead);
        graph.use(blurPass, velocityRes, RgAccess::SampledRead);
        graph.use(blurPass, hdrRes, RgAccess::StorageWrite);
    }
    // Task 11.2: TAA writes history[parity] from the scene target and history[1 - parity]; the post
    // chain and the HDR capture read what it wrote
    const bool taaRuns = impl_->taaThisFrame && motionRuns && hasPost;
    const uint32_t parity = taaRuns ? 1u - impl_->taaParity : 0u;
    const bool taaView = taaRuns && view.debugView == DebugView::TaaRejection;
    RgResource historyRes[2] = {RG_NO_RESOURCE, RG_NO_RESOURCE};
    if (taaRuns) {
        for (uint32_t i = 0; i < 2; ++i) {
            historyRes[i] = graph.importImage(i == 0 ? "taa_history0" : "taa_history1",
                                              impl_->historyStates[i]);
            resources.set(historyRes[i], impl_->taa.history(i), VK_NULL_HANDLE,
                          VK_IMAGE_ASPECT_COLOR_BIT);
        }
    }
    const RgPass taaPass = taaRuns ? graph.addPass("taa", true) : 0;
    const RgPass taaViewPass = taaView ? graph.addPass("taa_view", true) : 0;
    if (taaRuns) {
        graph.use(taaPass, hdrRes, RgAccess::SampledRead);
        graph.use(taaPass, velocityRes, RgAccess::SampledRead);
        graph.use(taaPass, depthRes, RgAccess::SampledRead);
        graph.use(taaPass, exposureRes, RgAccess::SampledRead);
        graph.use(taaPass, historyRes[1 - parity], RgAccess::SampledRead);
        graph.use(taaPass, historyRes[parity], RgAccess::StorageWrite,
                  true); // every pixel is written
    }
    if (taaView) {
        graph.use(taaViewPass, historyRes[parity], RgAccess::StorageWrite);
        graph.use(taaViewPass, velocityRes, RgAccess::SampledRead);
        graph.use(taaViewPass, hdrRes, RgAccess::StorageWrite);
    }
    // Task 11.3: a scene smaller than the output is upscaled by EASU when TAA does not do it (the
    // render_scale view draws its checkerboard in the same picture); RCAS sharpens the tonemapped
    // picture (drawn into an LDR image first)
    const bool checkerView = hasPost && view.debugView == DebugView::RenderScale;
    const bool scaledScene =
        impl_->sceneWidth != impl_->width || impl_->sceneHeight != impl_->height;
    const bool upscaleRuns = hasPost && !taaRuns && (scaledScene || checkerView);
    float sharpness = view.sharpness;
    if (sharpness < 0.0f) {
        sharpness = scaledScene ? 0.9f : 0.0f; // automatic: sharpen what was upscaled
    }
    sharpness = std::min(sharpness, 1.0f);
    const bool rcasRuns =
        hasPost && impl_->fsr.created() && sharpness > 0.0f &&
        (view.debugView == DebugView::None || view.debugView == DebugView::ShadowAtlas);
    impl_->upscaleThisFrame = upscaleRuns;
    impl_->rcasThisFrame = rcasRuns;
    RgResource upscaledRes = RG_NO_RESOURCE;
    RgResource ldrRes = RG_NO_RESOURCE;
    const Fsr::Push fsrPush = Fsr::makePush(impl_->width, impl_->height, impl_->sceneWidth,
                                            impl_->sceneHeight, 2.0f * (1.0f - sharpness));
    if (upscaleRuns) {
        std::string fsrError;
        const VkImageView before = impl_->fsr.upscaledView();
        STOK_VERIFY(
            impl_->fsr.ensureUpscaled(impl_->width, impl_->height, impl_->hdrView, &fsrError),
            "cannot create the upscaled picture: {}", fsrError);
        if (impl_->fsr.upscaledView() != before) { // new image: the post chain's input 3 points at
                                                   // it, and its layout starts undefined
            impl_->post.setInput(3, impl_->fsr.upscaledView());
            impl_->upscaledState = {};
        }
        upscaledRes = graph.importImage("fsr_upscaled", impl_->upscaledState);
        resources.set(upscaledRes, impl_->fsr.upscaledImage(), VK_NULL_HANDLE,
                      VK_IMAGE_ASPECT_COLOR_BIT);
    }
    if (rcasRuns) {
        std::string fsrError;
        const VkImageView before = impl_->fsr.ldrSrgbView();
        STOK_VERIFY(impl_->fsr.ensureLdr(impl_->width, impl_->height, &fsrError),
                    "cannot create the LDR picture: {}", fsrError);
        if (impl_->fsr.ldrSrgbView() != before) {
            impl_->ldrState = {};
        }
        ldrRes = graph.importImage("fsr_ldr", impl_->ldrState);
        resources.set(ldrRes, impl_->fsr.ldrImage(), VK_NULL_HANDLE, VK_IMAGE_ASPECT_COLOR_BIT);
    }
    const RgPass easuPass =
        upscaleRuns ? graph.addPass(checkerView ? "render_scale" : "easu", true) : 0;
    if (upscaleRuns) {
        graph.use(easuPass, hdrRes, RgAccess::SampledRead);
        graph.use(easuPass, upscaledRes, RgAccess::StorageWrite, true); // every pixel is written
    }
    // what the post chain, the tonemapper and the HDR capture read: the resolved history with TAA
    // (its debug view shows the scene target), the upscaled picture, or the scene target
    const RgResource resolvedRes =
        (taaRuns && !taaView) ? historyRes[parity] : (upscaleRuns ? upscaledRes : hdrRes);
    const uint32_t postInput = (taaRuns && !taaView) ? 1 + parity : (upscaleRuns ? 3u : 0u);
    // Without the post chain (no vfs, so no shaders) the scene target is blitted; with it, `post`
    // (compute) and `tonemap` (a full-screen draw) replace the blit
    const RgPass blitPass = hasPost ? 0 : graph.addPass("blit", true);
    const RgPass hdrCapturePass = (hasPost && capturing) ? graph.addPass("hdr_capture", true) : 0;
    const RgPass postPass = (hasPost && postCompute) ? graph.addPass("post", true) : 0;
    const RgPass tonemapPass = hasPost ? graph.addPass("tonemap", true) : 0;
    const RgPass rcasPass = rcasRuns ? graph.addPass("rcas", true) : 0;
    if (!hasPost) {
        graph.use(blitPass, hdrRes, RgAccess::TransferSrc);
        if (capturing) {
            graph.use(blitPass, hdrReadbackRes, RgAccess::TransferDst, true);
        }
        graph.use(blitPass, targetRes, RgAccess::TransferDst, true);
    } else {
        if (capturing) {
            graph.use(hdrCapturePass, resolvedRes, RgAccess::TransferSrc);
            graph.use(hdrCapturePass, hdrReadbackRes, RgAccess::TransferDst, true);
        }
        if (postCompute) {
            graph.use(postPass, resolvedRes, RgAccess::SampledRead);
            if (postParams.bloom) {
                graph.use(postPass, bloomRes, RgAccess::StorageWrite);
            }
            if (postParams.autoExposure) {
                graph.use(postPass, histogramRes, RgAccess::StorageWrite);
                graph.use(postPass, exposureRes, RgAccess::StorageWrite);
            }
        }
        graph.use(tonemapPass, resolvedRes, RgAccess::SampledRead);
        graph.use(tonemapPass, bloomRes, RgAccess::SampledRead); // bound, but only sampled when the
                                                                 // chain made it (a never-written
        graph.use(tonemapPass, exposureRes,
                  RgAccess::SampledRead); // image is just moved to the read layout)
        graph.use(tonemapPass, rcasRuns ? ldrRes : targetRes, RgAccess::ColorTarget, true);
        if (rcasRuns) {
            graph.use(rcasPass, ldrRes, RgAccess::SampledRead);
            graph.use(rcasPass, targetRes, RgAccess::ColorTarget, true);
        }
    }
    const RgPass layerPass = hasLayer ? graph.addPass("ui_rml", true) : 0;
    if (hasLayer) {
        graph.use(
            layerPass, targetRes,
            RgAccess::ColorTarget); // the game UI draws over the picture, under the ImGui overlay
    }
    const RgPass uiPass = hasUi ? graph.addPass("ui", true) : 0;
    if (hasUi) {
        graph.use(uiPass, targetRes,
                  RgAccess::ColorTarget); // the picture stays: the UI draws over it
    }
    const RgPass copyPass = (capturing || presenting) ? graph.addPass("copy_out", true) : 0;
    if (capturing || presenting) {
        graph.use(copyPass, targetRes, RgAccess::TransferSrc);
        if (capturing) {
            graph.use(copyPass, readbackRes, RgAccess::TransferDst, true);
        }
    }
    const RgPass presentPass = presenting ? graph.addPass("present", true) : 0;
    if (presenting) {
        graph.use(presentPass, targetRes, RgAccess::TransferSrc);
        graph.use(presentPass, swapchainRes, RgAccess::TransferDst, true);
    }
    {
        STOK_PROFILE_ZONE("render graph compile");
        std::string graphError;
        STOK_VERIFY(graph.compile(&graphError), "the frame's render graph is invalid: {}",
                    graphError);
    }
    const RgPlan &plan = graph.plan();
    impl_->graphPasses = static_cast<int64_t>(plan.passes.size());
    impl_->graphBarriers = plan.barriers;
    impl_->graphTransients = plan.transients;
    impl_->graphCulled = plan.culled;

    const std::vector<RgBarrier> *pending =
        nullptr; // the barriers in front of the pass being recorded
    const auto emit = [&] { recordGraphBarriers(commands, *pending, resources); };

    const auto recordSkin = [&] {
        device.beginPass("skin");
        STOK_PROFILE_ZONE("skin pass");
        emit();
        impl_->skinning.record(commands);
        device.endPass();
    };

    const auto recordCull = [&] {
        device.beginPass("cull");
        STOK_PROFILE_ZONE("cull pass");
        emit();
        const Impl::FrameData &frameData = impl_->frameData[gpu.currentSlot];
        impl_->culling.record(commands, frameData.drawAddress, frameData.sceneAddress,
                              impl_->occlusionThisFrame ? GpuCulling::Phase::Reuse
                                                        : GpuCulling::Phase::FrustumOnly);
        device.endPass();
    };

    const auto recordClusters = [&] {
        device.beginPass("light_clusters");
        STOK_PROFILE_ZONE("light clusters pass");
        emit();
        const Impl::FrameData &frameData = impl_->frameData[gpu.currentSlot];
        impl_->clusters.record(commands, gpu.currentSlot, frameData.sceneAddress,
                               frameData.sceneAddress + sizeof(SceneGpu), impl_->clusterLightCount);
        device.endPass();
    };

    const auto recordFogScatter = [&] {
        device.beginPass("fog_scatter");
        STOK_PROFILE_ZONE("fog scatter pass");
        emit();
        const Impl::FrameData &frameData = impl_->frameData[gpu.currentSlot];
        impl_->fogPush.scene = frameData.sceneAddress;
        impl_->fogPush.lights = frameData.sceneAddress + sizeof(SceneGpu);
        impl_->fog.recordScatter(commands, impl_->fogPush);
        ++impl_->fogFrames;
        device.endPass();
    };

    const auto recordFogIntegrate = [&] {
        device.beginPass("fog_integrate");
        STOK_PROFILE_ZONE("fog integrate pass");
        emit();
        impl_->fog.recordIntegrate(commands);
        device.endPass();
    };

    const auto recordParticleSim = [&] {
        device.beginPass("particles_sim");
        STOK_PROFILE_ZONE("particles sim pass");
        emit();
        impl_->particles.recordSim(commands, gpu.currentSlot,
                                   impl_->frameData[gpu.currentSlot].sceneAddress);
        device.endPass();
    };

    const auto recordParticles = [&] {
        device.beginPass("particles");
        STOK_PROFILE_ZONE("particles pass");
        emit();
        impl_->particles.recordDraw(
            commands, gpu.currentSlot, impl_->frameData[gpu.currentSlot].sceneAddress,
            impl_->hdrView, impl_->sceneWidth, impl_->sceneHeight, impl_->particleDebugThisFrame);
        device.endPass();
    };

    const auto recordGtao = [&] {
        device.beginPass("gtao");
        STOK_PROFILE_ZONE("gtao pass");
        emit();
        impl_->gtao.record(commands, impl_->gtaoPush);
        ++impl_->gtaoFrames;
        device.endPass();
    };

    const auto recordSsrHiz = [&] {
        device.beginPass("ssr_hiz");
        STOK_PROFILE_ZONE("ssr hiz pass");
        emit();
        impl_->ssr.recordHiz(commands, impl_->ssrThisFrame);
        device.endPass();
    };

    const auto recordSsrHistory = [&] {
        device.beginPass("ssr_history");
        STOK_PROFILE_ZONE("ssr history pass");
        emit();
        impl_->ssr.recordHistory(commands, impl_->ssrScale);
        ++impl_->ssrFrames;
        device.endPass();
    };

    const auto recordHiz = [&] {
        device.beginPass("hiz");
        STOK_PROFILE_ZONE("hiz pass");
        emit();
        impl_->hiz.record(commands);
        device.endPass();
    };

    const auto recordOcclude = [&] {
        device.beginPass("cull_occlude");
        STOK_PROFILE_ZONE("occlusion cull pass");
        emit();
        const Impl::FrameData &frameData = impl_->frameData[gpu.currentSlot];
        impl_->culling.record(commands, frameData.drawAddress, frameData.sceneAddress,
                              GpuCulling::Phase::Occlude);
        device.endPass();
    };

    // Task 10.3b: draws every bucket with one indirect call (the compute pass wrote the commands
    // and how many of them there are)
    const auto drawIndirectBuckets = [&](bool depthOnly, const VkViewport &viewport,
                                         const VkRect2D &scissor, uint32_t viewFlags,
                                         uint32_t firstList, uint32_t listCount) {
        STOK_PROFILE_ZONE("indirect draws");
        const Impl::FrameData &frameData = impl_->frameData[gpu.currentSlot];
        for (uint32_t list = firstList; list < firstList + listCount; ++list)
            for (uint32_t bucketIndex = 0; bucketIndex < impl_->buckets.size(); ++bucketIndex) {
                const Impl::IndirectBucket &bucket = impl_->buckets[bucketIndex];
                const int doubleSided = bucket.doubleSided ? 1 : 0;
                const bool meshShading = impl_->meshletsThisFrame;
                const VkPipeline pipeline =
                    meshShading ? (depthOnly ? impl_->meshletDepthPipelines[doubleSided]
                                             : impl_->meshletEqualPipelines[doubleSided])
                    : depthOnly ? impl_->depthPipelines[doubleSided]
                                : (impl_->prepassThisFrame ? impl_->litEqualPipelines[doubleSided]
                                                           : impl_->litPipelines[0][doubleSided]);
                vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
                vkCmdSetViewport(commands, 0, 1, &viewport);
                vkCmdSetScissor(commands, 0, 1, &scissor);
                MeshPushConstants constants{};
                constants.drawAddress = frameData.drawAddress;
                constants.materialAddress = frameData.materialAddress;
                constants.sceneAddress = frameData.sceneAddress;
                if (!depthOnly) {
                    constants.lightAddress = frameData.sceneAddress + sizeof(SceneGpu);
                    constants.overdrawAddress =
                        impl_->countingThisFrame ? frameData.overdrawAddress : 0;
                }
                constants.sourceAddress = impl_->culling.sourceAddress();
                constants.viewFlags = viewFlags | MESH_VIEW_FLAG_INDIRECT;
                if (meshShading) {
                    constants.viewFlags |= (bucket.doubleSided ? 0u : MESH_VIEW_FLAG_CONE) |
                                           (depthOnly ? 0u : MESH_VIEW_FLAG_COUNT_MESHLETS);
                    constants.meshletAddress = impl_->meshlets.address();
                    constants.meshCommandAddress = impl_->culling.commandAddress();
                    constants.meshletStatsAddress = impl_->culling.meshletStatsAddress();
                    constants.commandBase =
                        static_cast<uint32_t>(impl_->culling.commandOffset(bucketIndex, list) /
                                              GpuCulling::COMMAND_BYTES);
                }
                vkCmdPushConstants(commands, impl_->quadLayout, impl_->pushStages, 0,
                                   sizeof(constants), &constants);
                if (meshShading) {
                    vkCmdDrawMeshTasksIndirectCountEXT(
                        commands, impl_->culling.commandBuffer(),
                        impl_->culling.commandOffset(bucketIndex, list),
                        impl_->culling.counterBuffer(),
                        GpuCulling::counterOffset(bucketIndex, list), bucket.capacity,
                        GpuCulling::COMMAND_BYTES);
                    ++impl_->drawCalls;
                    continue;
                }
                vkCmdBindIndexBuffer(commands, bucket.indexBuffer, 0, VK_INDEX_TYPE_UINT32);
                vkCmdDrawIndexedIndirectCount(commands, impl_->culling.commandBuffer(),
                                              impl_->culling.commandOffset(bucketIndex, list),
                                              impl_->culling.counterBuffer(),
                                              GpuCulling::counterOffset(bucketIndex, list),
                                              bucket.capacity, GpuCulling::COMMAND_BYTES);
                ++impl_->drawCalls;
            }
    };

    const auto recordIbl = [&] {
        // Task 5.7: sky or HDRI -> environment cube and mips -> irradiance, prefiltered specular;
        // the BRDF lookup table the first time
        device.beginPass("ibl");
        STOK_PROFILE_ZONE("ibl pass");
        emit();
        impl_->environment.record(commands, impl_->envThisFrame);
        device.endPass();
    };

    const auto recordShadow = [&] {
        // Task 5.5: every cascade is one depth-only render pass over the casters, into its own
        // layer of the shadow map
        device.beginPass("shadow");
        STOK_PROFILE_ZONE("shadow pass");
        emit();
        const VkDescriptorSet sets[] = {
            impl_->textureSet, impl_->samplerSets[static_cast<int>(SamplerKind::Trilinear)]};
        const VkViewport viewport{0.0f,
                                  0.0f,
                                  static_cast<float>(impl_->shadowSize),
                                  static_cast<float>(impl_->shadowSize),
                                  0.0f,
                                  1.0f};
        const VkRect2D scissor{{0, 0}, {impl_->shadowSize, impl_->shadowSize}};
        for (uint32_t cascade = 0; cascade < impl_->cascades.count; ++cascade) {
            VkRenderingAttachmentInfo depthAttachment{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
            depthAttachment.imageView = impl_->shadowLayerViews[cascade];
            depthAttachment.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
            depthAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            depthAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            depthAttachment.clearValue.depthStencil = {
                1.0f, 0}; // not reversed: 1 is the far side, everything in front of it is lit
            VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
            rendering.renderArea = scissor;
            rendering.layerCount = 1;
            rendering.pDepthAttachment = &depthAttachment;
            vkCmdBeginRendering(commands, &rendering);
            if (!impl_->shadowCasters.empty()) {
                vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, impl_->shadowPipeline);
                vkCmdSetViewport(commands, 0, 1, &viewport);
                vkCmdSetScissor(commands, 0, 1, &scissor);
                vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                        impl_->quadLayout, 0, 2, sets, 0, nullptr);
                VkBuffer boundIndex = VK_NULL_HANDLE;
                for (const PreparedDraw &draw : impl_->shadowCasters) {
                    MeshPushConstants constants{};
                    constants.drawAddress = meshFrame.drawAddress;
                    constants.materialAddress = meshFrame.materialAddress;
                    constants.vertexAddress = draw.vertexAddress;
                    constants.sceneAddress = meshFrame.sceneAddress;
                    constants.drawIndex = draw.recordIndex;
                    constants.viewFlags =
                        cascade; // the shadow vertex shader picks its matrix with it
                    vkCmdPushConstants(commands, impl_->quadLayout, impl_->pushStages, 0,
                                       sizeof(constants), &constants);
                    if (draw.indexBuffer != boundIndex) {
                        vkCmdBindIndexBuffer(commands, draw.indexBuffer, 0, VK_INDEX_TYPE_UINT32);
                        boundIndex = draw.indexBuffer;
                    }
                    vkCmdDrawIndexed(commands, draw.indexCount, 1, draw.firstIndex,
                                     draw.vertexOffset, 0);
                    ++impl_->drawCalls;
                    ++impl_->shadowDrawCalls;
                }
            }
            vkCmdEndRendering(commands);
        }
        device.endPass();
    };

    const auto recordShadowAtlas = [&] {
        // Task 5.6: one render pass over the whole atlas (cleared to the far side), then every tile
        // is the casters seen from one light face
        device.beginPass("shadow_atlas");
        STOK_PROFILE_ZONE("shadow atlas pass");
        emit();
        const VkDescriptorSet sets[] = {
            impl_->textureSet, impl_->samplerSets[static_cast<int>(SamplerKind::Trilinear)]};
        const VkRect2D whole{{0, 0}, {impl_->atlasSize, impl_->atlasSize}};
        VkRenderingAttachmentInfo depthAttachment{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        depthAttachment.imageView = impl_->atlasView;
        depthAttachment.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
        depthAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        depthAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        depthAttachment.clearValue.depthStencil = {1.0f, 0};
        VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
        rendering.renderArea = whole;
        rendering.layerCount = 1;
        rendering.pDepthAttachment = &depthAttachment;
        vkCmdBeginRendering(commands, &rendering);
        if (!impl_->shadowCasters.empty()) {
            vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, impl_->shadowPipeline);
            vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, impl_->quadLayout, 0,
                                    2, sets, 0, nullptr);
            const uint32_t tilesPerRow = impl_->atlasSize / impl_->atlasTile;
            for (uint32_t tileIndex = 0; tileIndex < impl_->atlasPlan.tiles.size(); ++tileIndex) {
                const AtlasTile &tile = impl_->atlasPlan.tiles[tileIndex];
                const VkViewport viewport{static_cast<float>(tile.x * impl_->atlasTile),
                                          static_cast<float>(tile.y * impl_->atlasTile),
                                          static_cast<float>(impl_->atlasTile),
                                          static_cast<float>(impl_->atlasTile),
                                          0.0f,
                                          1.0f};
                const VkRect2D scissor{{static_cast<int32_t>(tile.x * impl_->atlasTile),
                                        static_cast<int32_t>(tile.y * impl_->atlasTile)},
                                       {impl_->atlasTile, impl_->atlasTile}};
                STOK_ASSERT(tile.x < tilesPerRow && tile.y < tilesPerRow,
                            "atlas tile {} is outside the atlas", tileIndex);
                vkCmdSetViewport(commands, 0, 1, &viewport);
                vkCmdSetScissor(commands, 0, 1, &scissor);
                VkBuffer boundIndex = VK_NULL_HANDLE;
                for (const PreparedDraw &draw : impl_->shadowCasters) {
                    MeshPushConstants constants{};
                    constants.drawAddress = meshFrame.drawAddress;
                    constants.materialAddress = meshFrame.materialAddress;
                    constants.vertexAddress = draw.vertexAddress;
                    constants.sceneAddress = meshFrame.sceneAddress;
                    constants.drawIndex = draw.recordIndex;
                    constants.viewFlags =
                        0x100u |
                        tileIndex; // the shadow vertex shader takes the atlas matrix of this tile
                    vkCmdPushConstants(commands, impl_->quadLayout, impl_->pushStages, 0,
                                       sizeof(constants), &constants);
                    if (draw.indexBuffer != boundIndex) {
                        vkCmdBindIndexBuffer(commands, draw.indexBuffer, 0, VK_INDEX_TYPE_UINT32);
                        boundIndex = draw.indexBuffer;
                    }
                    vkCmdDrawIndexed(commands, draw.indexCount, 1, draw.firstIndex,
                                     draw.vertexOffset, 0);
                    ++impl_->drawCalls;
                    ++impl_->atlasDrawCalls;
                }
            }
        }
        vkCmdEndRendering(commands);
        device.endPass();
    };

    const auto recordPrepass = [&](bool second) {
        // Task 5.3: the opaque and masked meshes, depth only (the vertex stage of the lit pass, so
        // the depths match bit for bit)
        device.beginPass(second ? "depth_prepass2" : "depth_prepass");
        STOK_PROFILE_ZONE("depth prepass");
        emit();
        VkRenderingAttachmentInfo depthAttachment{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        depthAttachment.imageView = impl_->depthView;
        depthAttachment.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
        depthAttachment.loadOp =
            second ? VK_ATTACHMENT_LOAD_OP_LOAD
                   : VK_ATTACHMENT_LOAD_OP_CLEAR; // the second one adds to the first's depth
        depthAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE; // the lit pass tests against it
        depthAttachment.clearValue.depthStencil = {DEPTH_CLEAR, 0};
        VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
        rendering.renderArea = {{0, 0}, {impl_->sceneWidth, impl_->sceneHeight}};
        rendering.layerCount = 1;
        rendering.pDepthAttachment = &depthAttachment;
        vkCmdBeginRendering(commands, &rendering);
        const VkViewport viewport{0.0f,
                                  0.0f,
                                  static_cast<float>(impl_->sceneWidth),
                                  static_cast<float>(impl_->sceneHeight),
                                  0.0f,
                                  1.0f};
        const VkRect2D scissor{{0, 0}, {impl_->sceneWidth, impl_->sceneHeight}};
        const VkDescriptorSet sets[] = {
            impl_->textureSet, impl_->samplerSets[static_cast<int>(SamplerKind::Trilinear)]};
        vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, impl_->quadLayout, 0, 2,
                                sets, 0, nullptr);
        VkPipeline bound = VK_NULL_HANDLE;
        uint32_t drawIndex = 0;
        VkBuffer boundIndex = VK_NULL_HANDLE;
        drawIndirectBuckets(true, viewport, scissor, 0, second ? 1 : 0, 1);
        static const std::vector<PreparedDraw> none;
        for (const PreparedDraw &draw :
             second ? none : impl_->prepared) { // the second pass has only indirect draws
            ++drawIndex;
            if (draw.depthPipeline == VK_NULL_HANDLE) {
                continue;
            }
            if (draw.depthPipeline != bound) {
                vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, draw.depthPipeline);
                vkCmdSetViewport(commands, 0, 1, &viewport);
                vkCmdSetScissor(commands, 0, 1, &scissor);
                bound = draw.depthPipeline;
            }
            MeshPushConstants constants{};
            constants.drawAddress = meshFrame.drawAddress;
            constants.materialAddress = meshFrame.materialAddress;
            constants.vertexAddress = draw.vertexAddress;
            constants.sceneAddress = meshFrame.sceneAddress;
            constants.drawIndex = draw.recordIndex;
            vkCmdPushConstants(commands, impl_->quadLayout, impl_->pushStages, 0, sizeof(constants),
                               &constants);
            if (draw.indexBuffer != boundIndex) {
                vkCmdBindIndexBuffer(commands, draw.indexBuffer, 0, VK_INDEX_TYPE_UINT32);
                boundIndex = draw.indexBuffer;
            }
            vkCmdDrawIndexed(commands, draw.indexCount, 1, draw.firstIndex, draw.vertexOffset, 0);
            ++impl_->drawCalls;
            ++impl_->prepassDraws;
        }
        vkCmdEndRendering(commands);
        device.endPass();
    };

    // Task 5.7: the environment behind the meshes, in lit views only (the unlit views keep their
    // clear colour)
    const bool skyVisible = impl_->litThisFrame && !rawDebugView(view.debugView) &&
                            view.environment.showBackground &&
                            impl_->skyPipeline != VK_NULL_HANDLE &&
                            Environment::effectiveMode(impl_->envThisFrame) != EnvironmentMode::Off;
    const auto recordScene = [&] {
        device.beginPass("scene");
        emit();
        {
            STOK_PROFILE_ZONE("clear pass");
            VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
            color.imageView = impl_->hdrView;
            color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            std::memcpy(color.clearValue.color.float32, view.clearColor,
                        sizeof(color.clearValue.color.float32));
            VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
            rendering.renderArea = {{0, 0}, {impl_->sceneWidth, impl_->sceneHeight}};
            rendering.layerCount = 1;
            rendering.colorAttachmentCount = 1;
            rendering.pColorAttachments = &color;
            VkRenderingAttachmentInfo depthAttachment{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
            depthAttachment.imageView = impl_->depthView;
            depthAttachment.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
            depthAttachment.loadOp = prepass
                                         ? VK_ATTACHMENT_LOAD_OP_LOAD
                                         : VK_ATTACHMENT_LOAD_OP_CLEAR; // the pre-pass filled it
            depthAttachment.storeOp =
                (motionRuns || particlesRun)
                    ? VK_ATTACHMENT_STORE_OP_STORE
                    : VK_ATTACHMENT_STORE_OP_DONT_CARE; // the motion vectors read it
            depthAttachment.clearValue.depthStencil = {DEPTH_CLEAR, 0};
            rendering.pDepthAttachment = &depthAttachment;
            vkCmdBeginRendering(commands, &rendering);
            if (skyVisible) {
                STOK_PROFILE_ZONE("sky");
                const VkViewport viewport{0.0f,
                                          0.0f,
                                          static_cast<float>(impl_->sceneWidth),
                                          static_cast<float>(impl_->sceneHeight),
                                          0.0f,
                                          1.0f};
                const VkRect2D scissor{{0, 0}, {impl_->sceneWidth, impl_->sceneHeight}};
                const VkDescriptorSet sets[] = {
                    impl_->textureSet, impl_->samplerSets[static_cast<int>(SamplerKind::Trilinear)],
                    impl_->shadowSet};
                vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, impl_->skyPipeline);
                vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                        impl_->quadLayout, 0, 3, sets, 0, nullptr);
                vkCmdSetViewport(commands, 0, 1, &viewport);
                vkCmdSetScissor(commands, 0, 1, &scissor);
                struct SkyPushConstants {
                    float inverseViewProjection[16];
                    float cameraScale[4];
                    float
                        fog[4]; // x = 1: the fog volume (set 2, binding 12) is applied (Task 11.10)
                } sky{};
                sky.fog[0] = impl_->fogThisFrame ? 1.0f : 0.0f;
                const glm::mat4 inverse =
                    glm::inverse(glm::make_mat4(view.list.camera.viewProjection));
                std::memcpy(sky.inverseViewProjection, glm::value_ptr(inverse),
                            sizeof(sky.inverseViewProjection));
                std::copy(view.list.camera.position, view.list.camera.position + 3,
                          sky.cameraScale);
                sky.cameraScale[3] = view.environment.intensity * view.exposure;
                vkCmdPushConstants(commands, impl_->quadLayout, impl_->pushStages, 0, sizeof(sky),
                                   &sky);
                vkCmdDraw(commands, 3, 1, 0, 0);
                ++impl_->drawCalls;
                ++impl_->skyDraws;
            }
            if (view.drawTestTriangle) {
                STOK_PROFILE_ZONE("test triangle");
                STOK_ASSERT(impl_->trianglePipeline != VK_NULL_HANDLE,
                            "drawTestTriangle needs RendererConfig::vfs");
                vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                  impl_->trianglePipeline);
                const VkViewport viewport{0.0f,
                                          0.0f,
                                          static_cast<float>(impl_->sceneWidth),
                                          static_cast<float>(impl_->sceneHeight),
                                          0.0f,
                                          1.0f};
                const VkRect2D scissor{{0, 0}, {impl_->sceneWidth, impl_->sceneHeight}};
                vkCmdSetViewport(commands, 0, 1, &viewport);
                vkCmdSetScissor(commands, 0, 1, &scissor);
                vkCmdDraw(commands, 3, 1, 0, 0);
                ++impl_->drawCalls;
            }
            if (!impl_->prepared.empty() || !impl_->buckets.empty()) {
                STOK_PROFILE_ZONE("draw meshes");
                const VkViewport viewport{0.0f,
                                          0.0f,
                                          static_cast<float>(impl_->sceneWidth),
                                          static_cast<float>(impl_->sceneHeight),
                                          0.0f,
                                          1.0f};
                const VkRect2D scissor{{0, 0}, {impl_->sceneWidth, impl_->sceneHeight}};
                const Impl::FrameData &frameData = impl_->frameData[gpu.currentSlot];
                const VkDescriptorSet sets[] = {
                    impl_->textureSet, impl_->samplerSets[static_cast<int>(SamplerKind::Trilinear)],
                    impl_->shadowSet};
                vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                        impl_->quadLayout, 0, 3, sets, 0, nullptr);
                VkPipeline bound = VK_NULL_HANDLE;
                uint32_t drawIndex = 0;
                // Task 5.9: the world first; then the view-model draws in the squeezed depth range
                // [1 - range, 1] (reversed-Z: nearer than the world)
                VkViewport viewModelViewport = viewport;
                viewModelViewport.minDepth = 1.0f - impl_->viewModelDepthRange;
                viewModelViewport.maxDepth = 1.0f;
                VkBuffer boundIndex = VK_NULL_HANDLE;
                if (impl_->gpuCullThisFrame) {
                    drawIndirectBuckets(
                        false, viewport, scissor,
                        (view.debugView == DebugView::Normals ? MESH_VIEW_FLAG_NORMALS : 0u) |
                            (view.debugView == DebugView::Wireframe ? 4u : 0u) |
                            (view.debugView == DebugView::EntityId ? 8u : 0u) |
                            litDebugFlags(view.debugView) |
                            (impl_->countingThisFrame ? MESH_VIEW_FLAG_COUNT_OVERDRAW : 0u),
                        0, impl_->occlusionThisFrame ? 2 : 1);
                }
                for (const PreparedDraw &draw : impl_->prepared) {
                    const bool viewModelDraw = drawIndex >= impl_->viewModelBase;
                    const VkViewport &drawViewport = viewModelDraw ? viewModelViewport : viewport;
                    if (viewModelDraw && drawIndex == impl_->viewModelBase) {
                        bound = VK_NULL_HANDLE; // the viewport is set together with the pipeline
                                                // below: set it again
                    }
                    const VkPipeline wanted = draw.pipeline;
                    if (wanted != bound) {
                        vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, wanted);
                        vkCmdSetViewport(commands, 0, 1, &drawViewport);
                        vkCmdSetScissor(commands, 0, 1, &scissor);
                        bound = wanted;
                    }
                    MeshPushConstants constants{};
                    constants.drawAddress = frameData.drawAddress;
                    constants.materialAddress = frameData.materialAddress;
                    constants.vertexAddress = draw.vertexAddress;
                    constants.sceneAddress = frameData.sceneAddress;
                    constants.lightAddress = frameData.sceneAddress + sizeof(SceneGpu);
                    constants.overdrawAddress =
                        impl_->countingThisFrame ? frameData.overdrawAddress : 0;
                    constants.drawIndex = draw.recordIndex;
                    ++drawIndex;
                    constants.viewFlags =
                        (view.debugView == DebugView::Normals ? MESH_VIEW_FLAG_NORMALS : 0u) |
                        (view.debugView == DebugView::Wireframe ? 4u : 0u) |
                        (view.debugView == DebugView::EntityId ? 8u : 0u) |
                        litDebugFlags(view.debugView) |
                        (impl_->countingThisFrame ? MESH_VIEW_FLAG_COUNT_OVERDRAW : 0u);
                    vkCmdPushConstants(commands, impl_->quadLayout, impl_->pushStages, 0,
                                       sizeof(constants), &constants);
                    if (draw.indexBuffer != boundIndex) {
                        vkCmdBindIndexBuffer(commands, draw.indexBuffer, 0, VK_INDEX_TYPE_UINT32);
                        boundIndex = draw.indexBuffer;
                    }
                    vkCmdDrawIndexed(commands, draw.indexCount, 1, draw.firstIndex,
                                     draw.vertexOffset, 0);
                    ++impl_->drawCalls;
                    impl_->trianglesDrawn += draw.indexCount / 3;
                }
            }
            if (!view.quads.empty()) {
                STOK_PROFILE_ZONE("draw quads");
                STOK_ASSERT(impl_->quadPipeline != VK_NULL_HANDLE,
                            "drawing quads needs RendererConfig::vfs");
                vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, impl_->quadPipeline);
                const VkViewport viewport{0.0f,
                                          0.0f,
                                          static_cast<float>(impl_->sceneWidth),
                                          static_cast<float>(impl_->sceneHeight),
                                          0.0f,
                                          1.0f};
                const VkRect2D scissor{{0, 0}, {impl_->sceneWidth, impl_->sceneHeight}};
                vkCmdSetViewport(commands, 0, 1, &viewport);
                vkCmdSetScissor(commands, 0, 1, &scissor);
                for (const QuadDraw &draw : view.quads) {
                    const TextureEntry *texture = impl_->textures.get(draw.texture);
                    STOK_VERIFY(texture != nullptr,
                                "RenderView::quads holds a null or destroyed texture handle");
                    STOK_VERIFY(draw.sampler < SamplerKind::Count_,
                                "RenderView::quads holds an invalid sampler kind");
                    const VkDescriptorSet sets[] = {
                        impl_->textureSet, impl_->samplerSets[static_cast<int>(draw.sampler)]};
                    vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                            impl_->quadLayout, 0, 2, sets, 0, nullptr);
                    QuadPushConstants constants{};
                    multiply(view.list.camera.viewProjection, draw.model, constants.mvp);
                    constants.uvScale[0] = draw.uvScale[0];
                    constants.uvScale[1] = draw.uvScale[1];
                    constants.textureIndex = texture->slot;
                    vkCmdPushConstants(commands, impl_->quadLayout, impl_->pushStages, 0,
                                       sizeof(constants), &constants);
                    vkCmdDraw(commands, 6, 1, 0, 0);
                    ++impl_->drawCalls;
                    ++impl_->quadsDrawn;
                    impl_->trianglesDrawn += 2;
                }
            }
            if ((!view.debugLines.empty() || !view.debugLinesOverlay.empty()) &&
                view.debugView != DebugView::EntityId) {
                STOK_PROFILE_ZONE("draw debug lines");
                STOK_ASSERT(impl_->debugLinePipelines[0] != VK_NULL_HANDLE,
                            "drawing debug lines needs RendererConfig::vfs");
                const uint64_t address = impl_->uploadDebugLines(view);
                const VkViewport viewport{0.0f,
                                          0.0f,
                                          static_cast<float>(impl_->sceneWidth),
                                          static_cast<float>(impl_->sceneHeight),
                                          0.0f,
                                          1.0f};
                const VkRect2D scissor{{0, 0}, {impl_->sceneWidth, impl_->sceneHeight}};
                const uint32_t counts[2] = {
                    static_cast<uint32_t>(view.debugLines.size() / 2 * 2),
                    static_cast<uint32_t>(view.debugLinesOverlay.size() / 2 * 2)};
                uint32_t first = 0;
                for (int mode = 0; mode < 2; ++mode) {
                    if (counts[mode] != 0) {
                        struct {
                            float viewProjection[16];
                            uint64_t vertices;
                        } constants{};
                        std::memcpy(constants.viewProjection, view.list.camera.viewProjection,
                                    sizeof(constants.viewProjection));
                        constants.vertices =
                            address + static_cast<uint64_t>(first) * sizeof(DebugVertex);
                        vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                          impl_->debugLinePipelines[mode]);
                        vkCmdSetViewport(commands, 0, 1, &viewport);
                        vkCmdSetScissor(commands, 0, 1, &scissor);
                        vkCmdPushConstants(commands, impl_->quadLayout, impl_->pushStages, 0,
                                           sizeof(constants), &constants);
                        vkCmdDraw(commands, counts[mode], 1, 0, 0);
                        ++impl_->drawCalls;
                        impl_->debugLinesDrawn += counts[mode] / 2;
                        first += counts[mode];
                    }
                }
            }
            if (showAtlas) {
                STOK_PROFILE_ZONE("atlas inset");
                const float side = static_cast<float>(
                    std::max<uint32_t>(std::min(impl_->sceneWidth, impl_->sceneHeight) / 2, 1));
                const VkViewport viewport{
                    0.0f, static_cast<float>(impl_->sceneHeight) - side, side, side, 0.0f, 1.0f};
                const VkRect2D scissor{
                    {0, static_cast<int32_t>(impl_->sceneHeight - static_cast<uint32_t>(side))},
                    {static_cast<uint32_t>(side), static_cast<uint32_t>(side)}};
                const VkDescriptorSet sets[] = {
                    impl_->textureSet, impl_->samplerSets[static_cast<int>(SamplerKind::Trilinear)],
                    impl_->shadowSet};
                vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                  impl_->atlasViewPipeline);
                vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                        impl_->quadLayout, 0, 3, sets, 0, nullptr);
                vkCmdSetViewport(commands, 0, 1, &viewport);
                vkCmdSetScissor(commands, 0, 1, &scissor);
                vkCmdDraw(commands, 3, 1, 0, 0);
                ++impl_->drawCalls;
            }
            vkCmdEndRendering(commands);
        }
        if (impl_->meshletsThisFrame) {
            impl_->culling.recordMeshletStatsCopy(commands);
        }
        device.endPass();
    };

    const auto recordVelocity = [&] {
        device.beginPass("velocity");
        STOK_PROFILE_ZONE("velocity pass");
        emit();
        MotionVectors::Push push{};
        std::memcpy(push.reproject, impl_->velocityReproject, sizeof(push.reproject));
        push.jitter[0] = impl_->jitterNdc[0];
        push.jitter[1] = impl_->jitterNdc[1];
        impl_->motion.recordCamera(commands, push);
        device.endPass();
        ++impl_->motionFrames;
    };

    const auto fxPush = [&] {
        CameraFx::Push push{};
        const RenderCamera &cam = view.list.camera;
        push.focusDistance = cam.focusDistance;
        push.focalLength = cam.focalLength;
        push.aperture = std::max(cam.aperture, 0.5f);
        // the sensor height follows from the field of view: h = 2 f tan(fovY / 2)
        push.sensorHeight = 2.0f * cam.focalLength * std::tan(0.5f * cam.fovY);
        push.nearPlane = cam.nearPlane;
        push.farPlane = cam.farPlane;
        push.maxCoc = std::clamp(view.fx.dofMaxRadius, 1.0f, 32.0f);
        push.viewModelDepth =
            impl_->viewModelDraws > 0 ? 1.0f - impl_->viewModelDepthRange : 2.0f;
        push.shutter = std::clamp(view.fx.shutter, 0.0f, 2.0f);
        push.maxBlur = std::clamp(view.fx.motionBlurMax, 1.0f, 128.0f);
        return push;
    };

    const auto recordDof = [&] {
        device.beginPass("dof");
        STOK_PROFILE_ZONE("dof pass");
        emit();
        CameraFx::Push push = fxPush();
        push.samples = std::clamp(view.fx.dofSamples, 8u, 64u);
        impl_->fx.recordDof(commands, push);
        device.endPass();
        ++impl_->dofFrames;
    };

    const auto recordMotionBlur = [&] {
        device.beginPass("motion_blur");
        STOK_PROFILE_ZONE("motion blur pass");
        emit();
        CameraFx::Push push = fxPush();
        push.samples = std::clamp(view.fx.motionBlurSamples, 4u, 64u);
        impl_->fx.recordMotionBlur(commands, push);
        device.endPass();
        ++impl_->motionBlurFrames;
    };

    const auto recordVelocityObjects = [&] {
        device.beginPass("velocity_objects");
        STOK_PROFILE_ZONE("velocity objects pass");
        emit();
        VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        color.imageView = impl_->motion.view();
        color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        color.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD; // over the camera motion
        color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingAttachmentInfo depthAttachment{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        depthAttachment.imageView = impl_->depthView;
        depthAttachment.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
        depthAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        depthAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
        rendering.renderArea = {{0, 0}, {impl_->sceneWidth, impl_->sceneHeight}};
        rendering.layerCount = 1;
        rendering.colorAttachmentCount = 1;
        rendering.pColorAttachments = &color;
        rendering.pDepthAttachment = &depthAttachment;
        vkCmdBeginRendering(commands, &rendering);
        const VkViewport viewport{0.0f,
                                  0.0f,
                                  static_cast<float>(impl_->sceneWidth),
                                  static_cast<float>(impl_->sceneHeight),
                                  0.0f,
                                  1.0f};
        VkViewport viewModelViewport = viewport;
        viewModelViewport.minDepth = 1.0f - impl_->viewModelDepthRange;
        const VkRect2D scissor{{0, 0}, {impl_->sceneWidth, impl_->sceneHeight}};
        const VkDescriptorSet sets[] = {
            impl_->textureSet, impl_->samplerSets[static_cast<int>(SamplerKind::Trilinear)]};
        vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, impl_->quadLayout, 0, 2,
                                sets, 0, nullptr);
        VkBuffer boundIndex = VK_NULL_HANDLE;
        for (const PreparedDraw &draw : impl_->movingDraws) {
            vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS,
                              impl_->velocityPipelines[draw.doubleSided ? 1 : 0]);
            vkCmdSetViewport(commands, 0, 1, draw.viewModel ? &viewModelViewport : &viewport);
            vkCmdSetScissor(commands, 0, 1, &scissor);
            MeshPushConstants constants{};
            constants.drawAddress = meshFrame.drawAddress;
            constants.materialAddress = meshFrame.materialAddress;
            constants.vertexAddress = draw.vertexAddress;
            constants.sceneAddress = meshFrame.sceneAddress;
            constants.drawIndex = draw.recordIndex;
            vkCmdPushConstants(commands, impl_->quadLayout, impl_->pushStages, 0, sizeof(constants),
                               &constants);
            if (draw.indexBuffer != boundIndex) {
                vkCmdBindIndexBuffer(commands, draw.indexBuffer, 0, VK_INDEX_TYPE_UINT32);
                boundIndex = draw.indexBuffer;
            }
            vkCmdDrawIndexed(commands, draw.indexCount, 1, draw.firstIndex, draw.vertexOffset, 0);
            ++impl_->drawCalls;
            ++impl_->motionObjects;
        }
        vkCmdEndRendering(commands);
        device.endPass();
    };

    const auto recordVelocityView = [&] {
        device.beginPass("velocity_view");
        STOK_PROFILE_ZONE("velocity view pass");
        emit();
        impl_->motion.recordShow(commands);
        device.endPass();
    };

    const auto recordTaa = [&] {
        device.beginPass("taa");
        STOK_PROFILE_ZONE("taa pass");
        emit();
        Taa::Push push{};
        push.outputSize[0] = static_cast<float>(impl_->taa.outputWidth());
        push.outputSize[1] = static_cast<float>(impl_->taa.outputHeight());
        push.inputSize[0] = static_cast<float>(impl_->sceneWidth);
        push.inputSize[1] = static_cast<float>(impl_->sceneHeight);
        push.jitter[0] = impl_->jitterNdc[0] * 0.5f * static_cast<float>(impl_->sceneWidth);
        push.jitter[1] = impl_->jitterNdc[1] * 0.5f * static_cast<float>(impl_->sceneHeight);
        push.currentWeight = std::clamp(view.taaCurrentWeight, 0.01f, 1.0f);
        push.exposure = impl_->postThisFrame ? postParams.exposure : 1.0f;
        push.autoExposure =
            impl_->postThisFrame && postParams.autoExposure && impl_->post.exposureWritten() ? 1u
                                                                                             : 0u;
        push.reset = impl_->taaResetThisFrame ? 1u : 0u;
        impl_->taa.record(commands, parity, push);
        device.endPass();
        impl_->taaParity = parity;
        impl_->taaHistoryValid = true;
        ++impl_->taaFrames;
        impl_->taaResets += impl_->taaResetThisFrame ? 1 : 0;
    };

    const auto recordTaaView = [&] {
        device.beginPass("taa_view");
        STOK_PROFILE_ZONE("taa view pass");
        emit();
        impl_->taa.recordShow(commands, parity);
        device.endPass();
    };

    const auto recordBlit = [&] {
        device.beginPass("blit");
        // The scene target is finished: read it for the optional HDR capture and for the blit into
        // the 8-bit target (clamped to 0..1 and sRGB-encoded by the blit).
        STOK_PROFILE_ZONE("blit to target");
        emit();
        if (capturing) {
            VkBufferImageCopy hdrRegion{};
            hdrRegion.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            hdrRegion.imageExtent = {impl_->width, impl_->height, 1};
            vkCmdCopyImageToBuffer(commands, impl_->hdrImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                   impl_->hdrReadbackBuffer, 1, &hdrRegion);
        }
        VkImageBlit2 blitRegion{VK_STRUCTURE_TYPE_IMAGE_BLIT_2};
        blitRegion.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blitRegion.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blitRegion.srcOffsets[1] = {static_cast<int32_t>(impl_->width),
                                    static_cast<int32_t>(impl_->height), 1};
        blitRegion.dstOffsets[1] = blitRegion.srcOffsets[1];
        VkBlitImageInfo2 blitInfo{VK_STRUCTURE_TYPE_BLIT_IMAGE_INFO_2};
        blitInfo.srcImage = impl_->hdrImage;
        blitInfo.srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        blitInfo.dstImage = impl_->image;
        blitInfo.dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        blitInfo.regionCount = 1;
        blitInfo.pRegions = &blitRegion;
        blitInfo.filter = VK_FILTER_NEAREST; // same size
        vkCmdBlitImage2(commands, &blitInfo);
        device.endPass();
    };

    const auto recordHdrCapture = [&] {
        device.beginPass("hdr_capture");
        STOK_PROFILE_ZONE("hdr capture");
        emit();
        VkBufferImageCopy hdrRegion{};
        hdrRegion.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        hdrRegion.imageExtent = {impl_->width, impl_->height, 1};
        vkCmdCopyImageToBuffer(
            commands,
            (taaRuns && !taaView) ? impl_->taa.history(parity)
                                  : (upscaleRuns ? impl_->fsr.upscaledImage() : impl_->hdrImage),
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, impl_->hdrReadbackBuffer, 1, &hdrRegion);
        device.endPass();
    };

    const auto recordPost = [&] {
        // Task 5.8: luminance histogram and adapted exposure (auto exposure), then the bloom chain
        device.beginPass("post");
        STOK_PROFILE_ZONE("post pass");
        emit();
        impl_->post.recordCompute(commands, postParams, postInput);
        device.endPass();
    };

    const auto recordTonemap = [&] {
        device.beginPass("tonemap");
        STOK_PROFILE_ZONE("tonemap pass");
        emit();
        impl_->post.recordTonemap(commands, rcasRuns ? impl_->fsr.ldrSrgbView() : impl_->targetView,
                                  postParams, postInput);
        device.endPass();
        ++impl_->postFrames;
    };

    // Task 11.3: EASU (or the render_scale checkerboard) fills the upscaled picture the post chain
    // reads; RCAS sharpens the tonemapped picture
    const auto recordEasu = [&] {
        device.beginPass(checkerView ? "render_scale" : "easu");
        STOK_PROFILE_ZONE("fsr upscale pass");
        emit();
        if (checkerView) {
            impl_->fsr.recordChecker(commands, fsrPush);
        } else {
            impl_->fsr.recordEasu(commands, fsrPush);
            ++impl_->easuFrames;
        }
        device.endPass();
    };

    const auto recordRcas = [&] {
        device.beginPass("rcas");
        STOK_PROFILE_ZONE("fsr rcas pass");
        emit();
        impl_->fsr.recordRcas(commands, impl_->uiView, fsrPush);
        device.endPass();
        ++impl_->rcasFrames;
    };

    const auto recordUiLayerPass = [&] {
        // the barrier into the colour layout is recorded either way because the planner assumed the
        // pass ran
        impl_->layerVertices = 0;
        const bool draw = !view.offscreen && impl_->prepareUiLayer(view);
        if (draw) {
            device.beginPass("ui_rml");
        }
        emit();
        if (draw) {
            impl_->recordUiLayer(commands);
            device.endPass();
        }
    };

    const auto recordUiPass = [&] {
        // built here, after the scene is recorded, so the overlay shows this frame's counters; the
        // barrier into the colour layout is recorded either way because the planner assumed the
        // pass ran
        const bool draw =
            !view.offscreen &&
            impl_->prepareUi(view); // an offscreen frame (picking) leaves the UI alone
        if (draw) {
            device.beginPass("ui");
        }
        emit();
        if (draw) {
            impl_->recordUi(commands);
            device.endPass();
        }
    };

    const auto recordCopyOut = [&] {
        emit();
        if (capturing) {
            STOK_PROFILE_ZONE("copy to readback");
            VkBufferImageCopy region{};
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {impl_->width, impl_->height, 1};
            vkCmdCopyImageToBuffer(commands, impl_->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                   impl_->readbackBuffer, 1, &region);
            impl_->captureRecorded = true;
        }
    };

    const auto recordPresent = [&] {
        STOK_PROFILE_ZONE("blit to swapchain");
        device.beginPass("present");
        emit();
        GpuSwapchain &swapchain = *gpu.swapchain;
        VkImageBlit2 region{VK_STRUCTURE_TYPE_IMAGE_BLIT_2};
        region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.srcOffsets[1] = {static_cast<int32_t>(impl_->width),
                                static_cast<int32_t>(impl_->height), 1};
        region.dstOffsets[1] = {static_cast<int32_t>(swapchain.extent.width),
                                static_cast<int32_t>(swapchain.extent.height), 1};
        VkBlitImageInfo2 blit{VK_STRUCTURE_TYPE_BLIT_IMAGE_INFO_2};
        blit.srcImage = impl_->image;
        blit.srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        blit.dstImage = swapchainImage;
        blit.dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        blit.regionCount = 1;
        blit.pRegions = &region;
        blit.filter =
            VK_FILTER_NEAREST; // same size: a copy that converts RGBA to the swapchain's BGRA
        vkCmdBlitImage2(commands, &blit);
        device.endPass();
    };

    for (const RgPassPlan &passPlan : plan.passes) {
        pending = &passPlan.barriers;
        const RgPass id = passPlan.pass;
        if (skins && id == skinPass) {
            recordSkin();
        } else if (gpuCulls && id == cullPass) {
            recordCull();
        } else if (iblRuns && id == iblPass) {
            recordIbl();
        } else if (shadows && id == shadowPass) {
            recordShadow();
        } else if (atlasPassRuns && id == atlasPass) {
            recordShadowAtlas();
        } else if (prepass && id == prepassPass) {
            recordPrepass(false);
        } else if (occludes && id == hizPass) {
            recordHiz();
        } else if (occludes && id == occludePass) {
            recordOcclude();
        } else if (occludes && id == prepass2Pass) {
            recordPrepass(true);
        } else if (clusterRuns && id == clusterPass) {
            recordClusters();
        } else if (fogRuns && id == fogScatterPass) {
            recordFogScatter();
        } else if (fogRuns && id == fogIntegratePass) {
            recordFogIntegrate();
        } else if (gtaoRuns && id == gtaoPass) {
            recordGtao();
        } else if (particlesRun && id == particleSimPass) {
            recordParticleSim();
        } else if (ssrHizRuns && id == ssrHizPass) {
            recordSsrHiz();
        } else if (id == scenePass) {
            recordScene();
        } else if (particlesRun && id == particlesPass) {
            recordParticles();
        } else if (ssrHistoryRuns && id == ssrHistoryPass) {
            recordSsrHistory();
        } else if (motionRuns && id == velocityPass) {
            recordVelocity();
        } else if (motionObjects && id == velocityObjectsPass) {
            recordVelocityObjects();
        } else if (velocityView && id == velocityViewPass) {
            recordVelocityView();
        } else if (dofRuns && id == dofPass) {
            recordDof();
        } else if (blurRuns && id == blurPass) {
            recordMotionBlur();
        } else if (taaRuns && id == taaPass) {
            recordTaa();
        } else if (taaView && id == taaViewPass) {
            recordTaaView();
        } else if (upscaleRuns && id == easuPass) {
            recordEasu();
        } else if (!hasPost && id == blitPass) {
            recordBlit();
        } else if (hasPost && capturing && id == hdrCapturePass) {
            recordHdrCapture();
        } else if (postCompute && id == postPass) {
            recordPost();
        } else if (hasPost && id == tonemapPass) {
            recordTonemap();
        } else if (rcasRuns && id == rcasPass) {
            recordRcas();
        } else if (hasLayer && id == layerPass) {
            recordUiLayerPass();
        } else if (hasUi && id == uiPass) {
            recordUiPass();
        } else if ((capturing || presenting) && id == copyPass) {
            recordCopyOut();
        } else if (presenting && id == presentPass) {
            recordPresent();
        }
    }
    recordGraphBarriers(
        commands, plan.finalBarriers,
        resources); // the readback buffers go to the host, the swapchain image to the display
    impl_->depthState = plan.finalStates[depthRes];
    impl_->environmentState = plan.finalStates[environmentRes];
    impl_->irradianceState = plan.finalStates[irradianceRes];
    impl_->specularState = plan.finalStates[specularRes];
    impl_->brdfState = plan.finalStates[brdfRes];
    if (hasPost) {
        impl_->bloomState = plan.finalStates[bloomRes];
        impl_->histogramState = plan.finalStates[histogramRes];
        impl_->exposureState = plan.finalStates[exposureRes];
    }
    impl_->hdrState = plan.finalStates[hdrRes];
    impl_->ssrHistoryValid = ssrHistoryRuns; // the next frame reflects this one
    impl_->targetState = plan.finalStates[targetRes];
    if (upscaleRuns) {
        impl_->upscaledState = plan.finalStates[upscaledRes];
    }
    if (rcasRuns) {
        impl_->ldrState = plan.finalStates[ldrRes];
    }
    if (aoRes != RG_NO_RESOURCE) {
        impl_->aoState = plan.finalStates[aoRes];
    }
    if (motionRuns) {
        impl_->velocityState = plan.finalStates[velocityRes];
    }
    if (taaRuns) {
        impl_->historyStates[0] = plan.finalStates[historyRes[0]];
        impl_->historyStates[1] = plan.finalStates[historyRes[1]];
    } else {
        impl_->taaThisFrame = false; // the next TAA frame starts a new history
    }
    if (capturing) {
        impl_->readbackState = plan.finalStates[readbackRes];
        impl_->hdrReadbackState = plan.finalStates[hdrReadbackRes];
    }

    device.endFrame();
    ++impl_->frames;
}

MeshHandle Renderer::createMesh(const MeshData &data, const std::string &name, std::string *error) {
    STOK_PROFILE_ZONE("Renderer createMesh");
    if (impl_->meshPipeline == VK_NULL_HANDLE) {
        fail(error, std::format("cannot create mesh '{}': the renderer has no mesh pipeline "
                                "(RendererConfig::vfs is not set)",
                                name));
        return {};
    }
    if (data.vertices.empty() || data.indices.empty() || data.indices.size() % 3 != 0) {
        fail(error, std::format("cannot create mesh '{}': it needs vertices and a multiple of 3 "
                                "indices (got {} and {})",
                                name, data.vertices.size(), data.indices.size()));
        return {};
    }
    for (const uint32_t index : data.indices) {
        if (index >= data.vertices.size()) {
            fail(error,
                 std::format("cannot create mesh '{}': index {} is past the last of {} vertices",
                             name, index, data.vertices.size()));
            return {};
        }
    }

    uint32_t skinJoints = 0;
    if (!data.skin.empty()) {
        if (data.skin.size() != data.vertices.size()) {
            fail(error, std::format("cannot create mesh '{}': {} skin entries for {} vertices",
                                    name, data.skin.size(), data.vertices.size()));
            return {};
        }
        if (!impl_->skinning.created()) {
            fail(error,
                 std::format("cannot create mesh '{}': the renderer has no skinning pass", name));
            return {};
        }
        for (const MeshSkinVertex &s : data.skin) {
            for (int k = 0; k < 4; ++k) {
                if (s.joints[k] >= MAX_SKIN_JOINTS || !(s.weights[k] >= 0.0f) ||
                    !std::isfinite(s.weights[k])) {
                    fail(error, std::format("cannot create mesh '{}': a skin entry has joint {} "
                                            "(limit {}) or a negative or non-finite weight",
                                            name, s.joints[k], MAX_SKIN_JOINTS));
                    return {};
                }
                if (s.weights[k] > 0.0f) {
                    skinJoints = std::max<uint32_t>(skinJoints, s.joints[k] + 1u);
                }
            }
        }
    }
    if (!data.lightmapUvs.empty() && data.lightmapUvs.size() != data.vertices.size()) {
        fail(error, std::format("cannot create mesh '{}': {} lightmap UVs for {} vertices", name,
                                data.lightmapUvs.size(), data.vertices.size()));
        return {};
    }
    GpuDevice &device = *impl_->device;
    const uint64_t vertexBytes = data.vertices.size() * sizeof(MeshVertex);
    const uint64_t indexBytes = data.indices.size() * sizeof(uint32_t);
    // one block of the mesh arena: the vertices, then the indices (both start 16-byte aligned: 48
    // bytes per vertex)
    const uint64_t indexOffset =
        (vertexBytes + GeometryArena::ALIGNMENT - 1) & ~(GeometryArena::ALIGNMENT - 1);

    MeshEntry entry;
    entry.name = name;
    entry.indexCount = static_cast<uint32_t>(data.indices.size());
    entry.vertexCount = static_cast<uint32_t>(data.vertices.size());
    entry.skinJoints = skinJoints;
    if (impl_->device->info().meshShaders &&
        data.skin.empty()) { // Task 10.6: the meshlets of a range are built from these when it is
                             // first drawn
        entry.meshletId = impl_->nextMeshletId++;
        entry.cpuIndices = data.indices;
        entry.cpuPositions.reserve(data.vertices.size() * 3);
        for (const MeshVertex &vertex : data.vertices) {
            entry.cpuPositions.insert(entry.cpuPositions.end(), vertex.position,
                                      vertex.position + 3);
        }
    }
    std::string message;
    bool geometryOk = impl_->arena.allocate(indexOffset + indexBytes, &entry.geometry, &message);
    bool skinOk = true;
    if (geometryOk && !data.skin.empty()) {
        GpuBufferDesc skinDesc;
        skinDesc.size = data.skin.size() * sizeof(MeshSkinVertex);
        skinDesc.usage = GpuBufferUsage::DeviceAddress | GpuBufferUsage::TransferDst;
        skinDesc.tag = GpuMemoryTag::Geometry;
        skinDesc.name = "mesh." + name + ".skin";
        entry.skin = device.createBuffer(skinDesc, &message);
        skinOk = !entry.skin.isNull() &&
                 device.uploadToBuffer(entry.skin, 0, data.skin.data(), skinDesc.size, &message);
    }
    bool uvOk = true;
    if (geometryOk && skinOk && !data.lightmapUvs.empty()) {
        GpuBufferDesc uvDesc;
        uvDesc.size = data.lightmapUvs.size() * sizeof(MeshLightmapUv);
        uvDesc.usage = GpuBufferUsage::DeviceAddress | GpuBufferUsage::TransferDst;
        uvDesc.tag = GpuMemoryTag::Geometry;
        uvDesc.name = "mesh." + name + ".uv1";
        entry.uv1 = device.createBuffer(uvDesc, &message);
        uvOk = !entry.uv1.isNull() &&
               device.uploadToBuffer(entry.uv1, 0, data.lightmapUvs.data(), uvDesc.size, &message);
    }
    if (!geometryOk || !skinOk || !uvOk ||
        !impl_->arena.upload(entry.geometry, 0, data.vertices.data(), vertexBytes, &message) ||
        !impl_->arena.upload(entry.geometry, indexOffset, data.indices.data(), indexBytes,
                             &message)) {
        impl_->arena.release(entry.geometry); // nothing has been drawn with it
        device.destroyBuffer(entry.skin);
        device.destroyBuffer(entry.uv1);
        fail(error, std::format("cannot create mesh '{}': {}", name, message));
        return {};
    }
    entry.indexBase =
        static_cast<uint32_t>((entry.geometry.offset + indexOffset) / sizeof(uint32_t));
    for (int axis = 0; axis < 3; ++axis) {
        entry.boundsMin[axis] = entry.boundsMax[axis] = data.vertices[0].position[axis];
    }
    for (const MeshVertex &vertex : data.vertices) {
        for (int axis = 0; axis < 3; ++axis) {
            entry.boundsMin[axis] = std::min(entry.boundsMin[axis], vertex.position[axis]);
            entry.boundsMax[axis] = std::max(entry.boundsMax[axis], vertex.position[axis]);
        }
    }
    entry.vertexAddress = impl_->arena.address(entry.geometry);
    if (!entry.skin.isNull()) {
        entry.skinAddress = device.bufferAddress(entry.skin);
    }
    if (!entry.uv1.isNull()) {
        entry.uv1Address = device.bufferAddress(entry.uv1);
    }
    STOK_LOG_INFO(Render, "mesh '{}': {} vertices, {} triangles, {} bytes{}{}", name,
                  data.vertices.size(), data.indices.size() / 3,
                  vertexBytes + indexBytes + data.skin.size() * sizeof(MeshSkinVertex) +
                      data.lightmapUvs.size() * sizeof(MeshLightmapUv),
                  data.skin.empty() ? "" : ", skinned",
                  data.lightmapUvs.empty() ? "" : ", lightmap UVs");
    return impl_->meshes.create(std::move(entry));
}

bool Renderer::destroyMesh(MeshHandle mesh) {
    STOK_PROFILE_ZONE("Renderer destroyMesh");
    const MeshEntry *entry = impl_->meshes.get(mesh);
    if (entry == nullptr) {
        return false;
    }
    impl_->meshlets.forget(entry->meshletId);
    impl_->arena.release(
        entry->geometry); // reusable once the frames in flight that may still draw it are finished
    impl_->device->retireBuffer(entry->skin); // (a null handle is harmless)
    impl_->device->retireBuffer(entry->uv1);
    return impl_->meshes.destroy(mesh);
}

int64_t Renderer::meshCount() const {
    return static_cast<int64_t>(impl_->meshes.size());
}

// ---------------------------------------------------------------------------------------------------------------------------------
// Materials and per-draw data (Task 5.1)

bool Renderer::Impl::createFallbacks(std::string *error) {
    TextureData white;
    white.width = white.height = 1;
    white.format = GpuFormat::Rgba8Srgb;
    white.pixels = {255, 255, 255, 255};
    white.generateMips = false;
    TextureData flatNormal = white;
    flatNormal.format = GpuFormat::Rgba8Unorm;
    flatNormal.pixels = {128, 128, 255, 255}; // (0, 0, 1) in tangent space
    fallbackWhite = owner->createTexture(white, "fallback.white", error);
    if (fallbackWhite.isNull()) {
        return false;
    }
    fallbackNormal = owner->createTexture(flatNormal, "fallback.normal", error);
    if (fallbackNormal.isNull()) {
        return false;
    }
    MaterialGpu record{};
    std::string why;
    if (!packMaterial(MaterialDesc{}, &record, &why)) {
        return fail(error, "cannot make the default material: " + why);
    }
    materialRecords.push_back(record); // index 0
    return true;
}

// Checks `desc` and turns it into the GPU record: texture handles become slots of the bindless
// table.
bool Renderer::Impl::packMaterial(const MaterialDesc &desc, MaterialGpu *out, std::string *why) {
    auto finite = [](const float *values, size_t count) {
        return std::all_of(values, values + count, [](float v) { return std::isfinite(v); });
    };
    if (!finite(desc.baseColor, 4) || !finite(desc.emissive, 3) || !std::isfinite(desc.metallic) ||
        !std::isfinite(desc.roughness)) {
        *why = "a factor is not a finite number";
        return false;
    }
    if (!(desc.alphaCutoff >= 0.0f && desc.alphaCutoff <= 1.0f)) {
        *why = std::format("the alpha cutoff {} is outside 0..1", desc.alphaCutoff);
        return false;
    }
    uint32_t slots[MATERIAL_TEXTURE_SLOTS];
    for (size_t i = 0; i < MATERIAL_TEXTURE_SLOTS; ++i) {
        // no texture: the renderer's own 1x1 fallback, so the shader never branches on "has a
        // texture"
        const TextureHandle fallback =
            i == static_cast<size_t>(MaterialTextureSlot::Normal) ? fallbackNormal : fallbackWhite;
        const TextureEntry *texture =
            textures.get(desc.textures[i].isNull() ? fallback : desc.textures[i]);
        if (texture == nullptr) {
            *why = std::format("texture {} is a destroyed texture handle", i);
            return false;
        }
        slots[i] = texture->slot;
    }
    MaterialGpu record{};
    std::copy(desc.baseColor, desc.baseColor + 4, record.baseColor);
    std::copy(desc.emissive, desc.emissive + 3, record.emissive);
    record.surface[0] = desc.metallic;
    record.surface[1] = desc.roughness;
    record.info[0] = (desc.alphaMode == MaterialAlphaMode::Mask ? MATERIAL_FLAG_ALPHA_MASK : 0u) |
                     (desc.alphaMode == MaterialAlphaMode::Blend ? MATERIAL_FLAG_BLEND : 0u) |
                     (desc.doubleSided ? MATERIAL_FLAG_DOUBLE_SIDED : 0u);
    record.info[1] = static_cast<uint32_t>(std::lround(desc.alphaCutoff * 255.0f));
    std::copy(slots, slots + 4, record.textures0);
    record.textures1[0] = slots[static_cast<size_t>(MaterialTextureSlot::Emissive)];
    *out = record;
    return true;
}

MaterialHandle Renderer::createMaterial(const MaterialDesc &desc, const std::string &name,
                                        std::string *error) {
    STOK_PROFILE_ZONE("Renderer createMaterial");
    if (impl_->fallbackWhite.isNull()) {
        fail(error, std::format("cannot create material '{}': the renderer has no material support "
                                "(RendererConfig::vfs is not set)",
                                name));
        return {};
    }
    MaterialGpu record{};
    std::string why;
    if (!impl_->packMaterial(desc, &record, &why)) {
        fail(error, std::format("cannot create material '{}': {}", name, why));
        return {};
    }
    MaterialEntry entry;
    entry.desc = desc;
    entry.name = name;
    if (!impl_->freeMaterialIndices.empty()) {
        entry.index = impl_->freeMaterialIndices.back();
        impl_->freeMaterialIndices.pop_back();
        impl_->materialRecords[entry.index] = record;
    } else {
        entry.index = static_cast<uint32_t>(impl_->materialRecords.size());
        impl_->materialRecords.push_back(record);
    }
    ++impl_->materialVersion;
    return impl_->materials.create(std::move(entry));
}

bool Renderer::updateMaterial(MaterialHandle material, const MaterialDesc &desc,
                              std::string *error) {
    STOK_PROFILE_ZONE("Renderer updateMaterial");
    MaterialEntry *entry = impl_->materials.get(material);
    if (entry == nullptr) {
        return fail(error, "cannot update a material: the handle is null or stale");
    }
    MaterialGpu record{};
    std::string why;
    if (!impl_->packMaterial(desc, &record, &why)) {
        return fail(error, std::format("cannot update material '{}': {}", entry->name, why));
    }
    entry->desc = desc;
    impl_->materialRecords[entry->index] = record;
    ++impl_->materialVersion;
    return true;
}

bool Renderer::destroyMaterial(MaterialHandle material) {
    STOK_PROFILE_ZONE("Renderer destroyMaterial");
    const MaterialEntry *entry = impl_->materials.get(material);
    if (entry == nullptr) {
        return false;
    }
    // Every frame slot has its own copy of the records, so the index can be handed out again at
    // once: a frame in flight keeps reading its own copy until that slot is uploaded again.
    impl_->freeMaterialIndices.push_back(entry->index);
    ++impl_->materialVersion;
    return impl_->materials.destroy(material);
}

const MaterialDesc *Renderer::materialDesc(MaterialHandle material) const {
    const MaterialEntry *entry = impl_->materials.get(material);
    return entry != nullptr ? &entry->desc : nullptr;
}

int64_t Renderer::materialCount() const {
    return static_cast<int64_t>(impl_->materials.size());
}

void Renderer::setParticleEffects(std::span<const ParticleEffect> effects) {
    const size_t count = std::min<size_t>(effects.size(), MAX_PARTICLE_EFFECTS);
    impl_->particleEffects.assign(effects.begin(),
                                  effects.begin() + static_cast<std::ptrdiff_t>(count));
    if (impl_->particles.created()) {
        impl_->particles.setEffects(impl_->particleEffects);
    }
}

// Validates the frame's mesh draws, fills this frame slot's draw buffer and brings its copy of the
// material buffer up to date. Task 11.4: the lights a lit view shades: the clustered path takes
// more (the old loop pays for every light in every pixel)
uint32_t Renderer::Impl::lightLimit(const RenderView &view) const {
    (void)view;
    return lightsClusteredThisFrame ? MAX_CLUSTERED_LIGHTS : MAX_SHADED_LIGHTS;
}

void Renderer::Impl::prepareDraws(const RenderView &view) {
    STOK_PROFILE_ZONE("prepare draws");
    prepared.clear();
    drawsOpaque = drawsBlend = 0;
    instancesTotal = instancesUpdated = instancesUploadedBytes = 0;
    viewModelBase = 0;
    viewModelDraws = 0;
    viewModelDepthRange = std::clamp(view.list.viewModel.depthRange, 0.0001f, 0.5f);
    prepassThisFrame = false;
    gtaoThisFrame = false;
    ssrThisFrame = false;
    countingThisFrame = false;
    litThisFrame = shadowsThisFrame = atlasThisFrame = iblThisFrame = false;
    clustersThisFrame = false;
    lightsClusteredThisFrame = false;
    fogHistoryValid = fogThisFrame; // the last frame that ran the fog left the history
    fogThisFrame = false;
    decalsThisFrame = false;
    decalSelected.clear();
    decalCountThisFrame = decalDroppedThisFrame = decalSubmittedThisFrame = 0;
    lightmapDrawsThisFrame = lightmapAtlasesThisFrame = 0;
    probesThisFrame = false;
    probeCountThisFrame = probeSubmittedThisFrame = probeDroppedThisFrame = 0;
    particlesThisFrame = false;
    particleDebugThisFrame = false;
    particleEmittersThisFrame = 0;
    clusterLightCount = 0;
    movingDraws.clear();
    motionObjects = 0;
    // Task 11.2: TAA resolves the normal picture (and shows its own debug view); it needs the post
    // chain, the motion vectors and the jitter
    const bool taaWanted =
        taa.created() && post.created() && view.taa &&
        (view.debugView == DebugView::None || view.debugView == DebugView::ShadowAtlas ||
         view.debugView == DebugView::TaaRejection);
    taaResetThisFrame = taaWanted && (!taaHistoryValid || !taaThisFrame || view.resetHistory);
    taaThisFrame = taaWanted;
    if (!taaWanted) {
        taaHistoryValid = false;
    }
    // Task 11.1: lit views write motion vectors when asked (or to show them) and jitter their
    // projection by the Halton(2, 3) sequence
    const bool fxLit = fx.sized() && !unlitDebugView(view.debugView) &&
                       view.debugView != DebugView::Velocity;
    motionBlurThisFrame = fxLit && view.fx.motionBlur && motion.created();
    dofThisFrame = fxLit && view.fx.dof;
    motionThisFrame = motion.created() && !unlitDebugView(view.debugView) &&
                      (view.motionVectors || view.debugView == DebugView::Velocity || taaWanted ||
                       motionBlurThisFrame);
    jitterThisFrame = (view.jitter || taaWanted) && !unlitDebugView(view.debugView);
    jitterNdc[0] = jitterNdc[1] = 0.0f;
    if (jitterThisFrame) {
        // a smaller scene needs more phases to cover each output pixel (the upscaling reconstructs
        // from the jittered samples): 16 / scale^2, 16 .. 64
        const float ratio = static_cast<float>(sceneWidth) / static_cast<float>(width);
        jitterPhases = (sceneWidth == width && sceneHeight == height)
                           ? JITTER_PHASES
                           : std::clamp(static_cast<uint32_t>(std::ceil(
                                            static_cast<float>(JITTER_PHASES) / (ratio * ratio))),
                                        JITTER_PHASES, 4 * JITTER_PHASES);
        jitterIndex = static_cast<uint32_t>(frames % jitterPhases) + 1;
        jitterNdc[0] = (halton(jitterIndex, 2) - 0.5f) * 2.0f / static_cast<float>(sceneWidth);
        jitterNdc[1] = (halton(jitterIndex, 3) - 0.5f) * 2.0f / static_cast<float>(sceneHeight);
    }
    {
        glm::mat4 jittered = glm::make_mat4(view.list.camera.viewProjection);
        glm::mat4 shift(1.0f);
        shift[3][0] = jitterNdc[0];
        shift[3][1] = jitterNdc[1];
        jittered = shift * jittered;
        const glm::mat4 reproject =
            glm::make_mat4(view.list.camera.previousViewProjection) * glm::inverse(jittered);
        std::memcpy(velocityReproject, glm::value_ptr(reproject), sizeof(velocityReproject));
    }
    shadowCasters.clear();
    shadowCasterCount = shadowCascadeCount = shadowDrawCalls = 0;
    atlasLightCount = atlasDropped = atlasDrawCalls = 0;
    atlasPlan.tiles.clear();
    GpuDevice::Impl &gpu = gpuInternal(*device);
    FrameData &frame = frameData[gpu.currentSlot];
    skinning.begin(gpu.currentSlot);
    arena.collect();
    // Task 10.3b: the GPU does the culling of the opaque and masked static draws of lit views
    // (decided here: the candidate loop below fills the table)
    const bool gpuCullWanted = culling.created() && view.gpuCull && view.cull && view.gpuScene &&
                               !unlitDebugView(view.debugView) &&
                               view.debugView != DebugView::Overdraw;
    bool meshletsWanted =
        gpuCullWanted && view.meshlets && device->info().meshShaders && !meshletPipelinesFailed;
    if (meshletsWanted && meshletDepthPipelines[0] == VK_NULL_HANDLE) {
        std::string pipelineError;
        if (!createMeshletPipelines(&pipelineError)) {
            STOK_LOG_ERROR(Render, "cannot create the meshlet pipelines, drawing indexed: {}",
                           pipelineError);
            meshletPipelinesFailed = true;
            meshletsWanted = false;
        }
    }
    meshletsOk = true;
    meshletsThisFrame = false;
    buckets.clear();
    gpuCullThisFrame = false;
    occlusionThisFrame = false;
    gpuCullInstances = 0;
    captureVisibleThisFrame = view.captureVisible;
    preparedSlot = gpu.currentSlot;
    cpuVisible.clear();
    if (view.captureVisible) {
        cpuVisible.assign(view.list.draws.size(), 0);
    }
    if (culling.created()) {
        culling.begin(gpu.currentSlot,
                      gpuCullWanted ? static_cast<uint32_t>(view.list.draws.size()) : 0u);
    }
    if (frame.overdrawPending) { // the frame that used this slot is finished (beginFrame waited for
                                 // it)
        {
            std::lock_guard lock(gpu.resourceMutex);
            vmaInvalidateAllocation(gpu.allocator,
                                    gpu.buffers.get(frame.overdrawBuffer)->allocation, 0,
                                    sizeof(uint32_t));
        }
        overdrawFragments =
            *static_cast<const uint32_t *>(device->mappedData(frame.overdrawBuffer));
        frame.overdrawPending = false;
    }
    if (view.list.draws.empty()) {
        return;
    }
    STOK_ASSERT(meshPipeline != VK_NULL_HANDLE, "drawing meshes needs RendererConfig::vfs");
    // Task 11.4: the lit view lists its lights per cluster when asked, with a perspective camera
    // (the slices come from its depth range) Task 11.5: the decals the frame shades: the newest
    // decalLimit, the ones within reach of the camera (their fade distance plus the box radius)
    const bool wantLightClusters = view.clustered || view.debugView == DebugView::Clusters;
    if ((view.decals || view.debugView == DebugView::Decals) && !unlitDebugView(view.debugView)) {
        const size_t total = view.list.decals.size();
        decalSubmittedThisFrame = static_cast<uint32_t>(total);
        const size_t limit = std::min<size_t>({view.decalLimit, MAX_DECALS, total});
        const glm::vec3 eye(view.list.camera.position[0], view.list.camera.position[1],
                            view.list.camera.position[2]);
        for (size_t i = total - limit; i < total; ++i) {
            const RenderDecal &decal = view.list.decals[i];
            const glm::vec3 center(decal.model[12], decal.model[13], decal.model[14]);
            const float radius =
                0.5f * (glm::length(glm::vec3(decal.model[0], decal.model[1], decal.model[2])) +
                        glm::length(glm::vec3(decal.model[4], decal.model[5], decal.model[6])) +
                        glm::length(glm::vec3(decal.model[8], decal.model[9], decal.model[10])));
            if (glm::distance(center, eye) > decal.fadeDistance + radius) {
                continue;
            }
            decalSelected.push_back(static_cast<uint32_t>(i));
        }
        decalDroppedThisFrame = static_cast<uint32_t>(total - decalSelected.size());
    }
    // Task 11.10: the fog (a lit view with something to scatter: a perspective camera is checked
    // with the cluster range) lists the lights per cluster too
    const bool fogWanted =
        !fogFailed && (view.fog || view.debugView == DebugView::Fog) &&
        !unlitDebugView(view.debugView) &&
        (view.debugView == DebugView::None || view.debugView == DebugView::ShadowAtlas ||
         view.debugView == DebugView::RenderScale || view.debugView == DebugView::Fog) &&
        (view.fogDensity > 0.0f || !view.list.fogVolumes.empty());
    clustersThisFrame = clusters.created() && !unlitDebugView(view.debugView) &&
                        (wantLightClusters || fogWanted || !decalSelected.empty()) &&
                        LightClusters::depthRange(view.list.camera.viewProjection, &clusterRange[0],
                                                  &clusterRange[1]) &&
                        clusters.prepare(gpu.currentSlot, &clusterAddresses);
    lightsClusteredThisFrame = clustersThisFrame && wantLightClusters;
    if (!clustersThisFrame) {
        decalSelected.clear(); // no perspective camera or no cluster buffers: no decals
    }
    // The bullet hole for decals without a material of their own: a soot ring with a dark crater
    // and a ragged edge (colour + normal map)
    if (!decalSelected.empty() && materials.get(decalMaterial) == nullptr &&
        std::any_of(decalSelected.begin(), decalSelected.end(),
                    [&](uint32_t i) { return view.list.decals[i].material.isNull(); })) {
        constexpr uint32_t SIZE = 64;
        TextureData color, normal;
        color.width = color.height = normal.width = normal.height = SIZE;
        color.format = GpuFormat::Rgba8Srgb;
        normal.format = GpuFormat::Rgba8Unorm;
        color.pixels.resize(SIZE * SIZE * 4);
        normal.pixels.resize(SIZE * SIZE * 4);
        auto heightAt = [](float x,
                           float y) { // x, y in -1..1; a crater of radius 0.35 with a raised lip
            const float r = std::sqrt(x * x + y * y);
            const float ragged = 0.025f * std::sin(5.0f * std::atan2(y, x)) +
                                 0.015f * std::sin(11.0f * std::atan2(y, x) + 1.0f);
            const float edge = r - (0.35f + ragged);
            return edge < 0.0f ? -0.5f * (1.0f - r / 0.35f) - 0.1f
                               : 0.12f * std::exp(-edge * 14.0f);
        };
        for (uint32_t py = 0; py < SIZE; ++py) {
            for (uint32_t px = 0; px < SIZE; ++px) {
                const float x = (static_cast<float>(px) + 0.5f) / SIZE * 2.0f - 1.0f;
                const float y = 1.0f - (static_cast<float>(py) + 0.5f) / SIZE * 2.0f;
                const float r = std::sqrt(x * x + y * y);
                const float ragged = 0.025f * std::sin(5.0f * std::atan2(y, x)) +
                                     0.015f * std::sin(11.0f * std::atan2(y, x) + 1.0f);
                const float edge = r - (0.35f + ragged);
                const float soot = std::clamp(1.0f - r / 0.95f, 0.0f, 1.0f);
                const float alpha =
                    edge < 0.0f ? 1.0f
                                : 0.85f * soot * soot * std::clamp(1.0f - edge * 0.8f, 0.0f, 1.0f);
                const float shade = edge < 0.0f ? 0.1f : 0.2f + 0.3f * std::min(edge, 0.5f);
                uint8_t *c = &color.pixels[(py * SIZE + px) * 4];
                c[0] = c[1] = c[2] = static_cast<uint8_t>(std::clamp(shade, 0.0f, 1.0f) * 255.0f);
                c[3] = static_cast<uint8_t>(std::clamp(alpha, 0.0f, 1.0f) * 255.0f);
                const float step = 2.0f / SIZE;
                const float dx = (heightAt(x + step, y) - heightAt(x - step, y)) / (2.0f * step);
                const float dy = (heightAt(x, y + step) - heightAt(x, y - step)) / (2.0f * step);
                glm::vec3 n = glm::normalize(glm::vec3(-dx * 0.5f, -dy * 0.5f, 1.0f));
                uint8_t *m = &normal.pixels[(py * SIZE + px) * 4];
                m[0] = static_cast<uint8_t>(std::lround(n.x * 127.0f + 128.0f));
                m[1] = static_cast<uint8_t>(std::lround(n.y * 127.0f + 128.0f));
                m[2] = static_cast<uint8_t>(std::lround(n.z * 127.0f + 128.0f));
                m[3] = 255;
            }
        }
        std::string textureError;
        decalTextures[0] = owner->createTexture(color, "decal.bullet_hole.color", &textureError);
        decalTextures[1] = owner->createTexture(normal, "decal.bullet_hole.normal", &textureError);
        MaterialDesc desc;
        desc.roughness = 0.9f;
        desc.textures[static_cast<size_t>(MaterialTextureSlot::BaseColor)] = decalTextures[0];
        desc.textures[static_cast<size_t>(MaterialTextureSlot::Normal)] = decalTextures[1];
        decalMaterial = owner->createMaterial(desc, "decal.bullet_hole", &textureError);
        STOK_VERIFY(!decalMaterial.isNull(), "cannot make the bullet hole decal material: {}",
                    textureError);
    }

    // grows (and replaces, the old one is retired) a mapped per-frame buffer; true when it is a new
    // buffer
    auto ensure = [&](GpuBufferHandle &buffer, uint64_t &capacity, uint64_t needed,
                      uint64_t minimum, uint64_t *address, const char *what) {
        if (needed <= capacity) {
            return false;
        }
        if (!buffer.isNull()) {
            device->retireBuffer(buffer);
        }
        GpuBufferDesc desc;
        desc.size = std::max(needed * 2, minimum);
        desc.usage = GpuBufferUsage::Storage | GpuBufferUsage::DeviceAddress;
        desc.location = GpuMemoryLocation::Upload;
        desc.tag = GpuMemoryTag::Misc;
        desc.name = std::format("render.{}.{}", what, gpu.currentSlot);
        std::string error;
        buffer = device->createBuffer(desc, &error);
        STOK_VERIFY(!buffer.isNull(), "cannot create the {} buffer: {}", what, error);
        capacity = desc.size;
        *address = device->bufferAddress(buffer);
        return true;
    };
    auto flush = [&](GpuBufferHandle buffer, uint64_t bytes) {
        std::lock_guard lock(gpu.resourceMutex);
        vmaFlushAllocation(gpu.allocator, gpu.buffers.get(buffer)->allocation, 0, bytes);
    };

    {
        const uint64_t bytes = materialRecords.size() * sizeof(MaterialGpu);
        if (ensure(frame.materialBuffer, frame.materialCapacity, bytes, 256 * sizeof(MaterialGpu),
                   &frame.materialAddress, "materials")) {
            frame.materialVersionSeen = 0;
        }
        if (frame.materialVersionSeen != materialVersion) {
            std::memcpy(device->mappedData(frame.materialBuffer), materialRecords.data(), bytes);
            flush(frame.materialBuffer, bytes);
            frame.materialVersionSeen = materialVersion;
        }
    }

    // Task 5.9: who sees what (DrawFlags). The view-model draws are the owner-only ones of this
    // view's owner; the colour pass never draws them.
    const uint32_t viewOwner = view.list.owner;
    const auto ownedByView = [viewOwner](const MeshDraw &draw) {
        return viewOwner != 0 && draw.owner == viewOwner;
    };
    const auto isViewModel = [&](const MeshDraw &draw) {
        return (draw.flags & DRAW_OWNER_ONLY) != 0 && ownedByView(draw);
    };
    const auto inColourPass = [&](const MeshDraw &draw) {
        if ((draw.flags & (DRAW_SHADOW_ONLY | DRAW_OWNER_ONLY)) != 0) {
            return false;
        }
        return !((draw.flags & DRAW_HIDDEN_FROM_OWNER) != 0 && ownedByView(draw));
    };

    // Task 7.8c: a draw with a palette is deformed by the skinning pass; this registers it and
    // returns where its copy starts (-1 = static draw)
    const auto skinFor = [&](const MeshDraw &draw, const MeshEntry *mesh) -> int64_t {
        if (draw.skinMatrices == nullptr) {
            return -1;
        }
        STOK_VERIFY(
            mesh->skinAddress != 0,
            "MeshDraw has skin matrices but the mesh '{}' was created without a skin stream",
            mesh->name);
        STOK_VERIFY(draw.skinJointCount >= mesh->skinJoints &&
                        draw.skinJointCount <= MAX_SKIN_JOINTS,
                    "MeshDraw has {} skin matrices; the mesh '{}' needs {} and the limit is {}",
                    draw.skinJointCount, mesh->name, mesh->skinJoints, MAX_SKIN_JOINTS);
        return skinning.add(mesh, mesh->vertexAddress, mesh->skinAddress, mesh->vertexCount,
                            draw.skinMatrices, draw.skinJointCount);
    };

    size_t wanted = 0;
    for (const MeshDraw &draw : view.list.draws) {
        wanted +=
            (inColourPass(draw) || (isViewModel(draw) && (draw.flags & DRAW_SHADOW_ONLY) == 0)) ? 1
                                                                                                : 0;
    }
    if (wanted == 0) {
        return;
    }

    // Task 5.5: the shadowed light (the first directional one that asks) and the draws that cast
    // into it; their records follow the colour draws
    int shadowLight = -1;
    struct CasterSource {
        const MeshDraw *draw;
        uint32_t material;
        uint32_t slot; // the draw's position in the render list (its instance slot with
                       // render.gpu_scene)
    };
    std::vector<CasterSource> casterSources;
    if (!unlitDebugView(view.debugView) && view.shadow.enabled &&
        shadowPipeline != VK_NULL_HANDLE) {
        const size_t lightCount = std::min<size_t>(view.list.lights.size(), lightLimit(view));
        for (size_t i = 0; i < lightCount && shadowLight < 0; ++i) {
            if (view.list.lights[i].type == LightType::Directional &&
                view.list.lights[i].castsShadows) {
                shadowLight = static_cast<int>(i);
            }
        }
    }
    // Task 5.6: the spot and point lights that ask for shadows share the atlas; the planner gives
    // tiles to the biggest on screen first
    std::vector<size_t> atlasLightIndex; // RenderList::lights index of each light that asked
    std::vector<AtlasLightInput> atlasInputs;
    if (!unlitDebugView(view.debugView) && view.shadow.enabled && view.shadow.atlasBudget > 0 &&
        shadowPipeline != VK_NULL_HANDLE) {
        const size_t lightCount = std::min<size_t>(view.list.lights.size(), lightLimit(view));
        for (size_t i = 0; i < lightCount; ++i) {
            const RenderLight &light = view.list.lights[i];
            if (light.type == LightType::Directional || !light.castsShadows) {
                continue;
            }
            AtlasLightInput input;
            input.point = light.type == LightType::Point;
            std::copy(light.position, light.position + 3, input.position);
            std::copy(light.direction, light.direction + 3, input.direction);
            input.range = light.range;
            input.outerConeDegrees = light.outerConeDegrees;
            atlasInputs.push_back(input);
            atlasLightIndex.push_back(i);
        }
    }
    bool atlasWanted = false;
    if (!atlasInputs.empty()) {
        STOK_PROFILE_ZONE("plan shadow atlas");
        AtlasPlanInput plan;
        plan.lights = atlasInputs;
        std::copy(view.list.camera.position, view.list.camera.position + 3, plan.cameraPosition);
        plan.tilesPerRow = atlasSize / atlasTile;
        plan.budget = static_cast<uint32_t>(
            std::clamp(view.shadow.atlasBudget, 0, static_cast<int>(MAX_ATLAS_TILES)));
        std::string why;
        if (planShadowAtlas(plan, &atlasPlan, &why)) {
            atlasWanted = !atlasPlan.tiles.empty();
            atlasDropped = atlasPlan.dropped;
        } else {
            atlasPlan.tiles.clear();
            atlasPlan.lights.clear();
            if (!shadowWarned) {
                shadowWarned = true;
                STOK_LOG_WARN(Render, "no local light shadows: {}", why);
            }
        }
    }
    if (shadowLight >= 0 || atlasWanted) {
        STOK_PROFILE_ZONE("collect shadow casters");
        for (const MeshDraw &draw : view.list.draws) {
            if ((draw.flags & (DRAW_CASTS_SHADOW | DRAW_SHADOW_ONLY)) == 0 ||
                ((draw.flags & DRAW_OWNER_ONLY) != 0 && !ownedByView(draw))) {
                continue;
            }
            const MeshEntry *mesh = meshes.get(draw.mesh);
            STOK_VERIFY(mesh != nullptr,
                        "RenderView::meshes holds a null or destroyed mesh handle");
            const uint32_t drawCount =
                draw.indexCount != 0 ? draw.indexCount : mesh->indexCount - draw.firstIndex;
            STOK_VERIFY(draw.firstIndex <= mesh->indexCount &&
                            drawCount <= mesh->indexCount - draw.firstIndex && drawCount % 3 == 0,
                        "MeshDraw index range {}+{} is outside the mesh '{}' ({} indices) or not "
                        "whole triangles",
                        draw.firstIndex, drawCount, mesh->name, mesh->indexCount);
            uint32_t materialIndex = 0;
            if (!draw.material.isNull()) {
                const MaterialEntry *material = materials.get(draw.material);
                STOK_VERIFY(material != nullptr, "MeshDraw holds a destroyed material handle");
                materialIndex = material->index;
            }
            if ((materialRecords[materialIndex].info[0] & MATERIAL_FLAG_BLEND) != 0) {
                continue; // transparent surfaces do not cast (they would need coloured, partial
                          // shadows)
            }
            PreparedDraw entry;
            entry.mesh = mesh;
            entry.indexCount = drawCount;
            entry.firstIndex = draw.firstIndex + mesh->indexBase;
            entry.vertexOffset = draw.vertexOffset;
            entry.vertexAddress = mesh->vertexAddress;
            entry.skinFirstVertex = skinFor(draw, mesh);
            entry.indexBuffer = arena.buffer(mesh->geometry);
            entry.recordIndex = static_cast<uint32_t>(&draw - view.list.draws.data());
            shadowCasters.push_back(entry);
            casterSources.push_back({&draw, materialIndex, entry.recordIndex});
        }
    }
    // Task 11.9c (decision 105): where a draw reads its lightmap: the bindless slot of its atlas
    // and the address of its mesh's uv1 stream; slot -1 = none (the cvar is off, the draw has no
    // lightmap, its atlas is not a texture of this renderer or still loading, or its mesh has no
    // lightmap UVs)
    const bool lightmapsOn =
        (view.lightmaps || view.debugView == DebugView::Lightmap) && !view.lightmapTextures.empty();
    struct LightmapSource {
        int32_t slot = -1;
        uint64_t uv = 0;
    };
    const auto lightmapOf = [&](const MeshDraw &draw) {
        LightmapSource source;
        if (!lightmapsOn || draw.lightmap < 0 ||
            static_cast<size_t>(draw.lightmap) >= view.lightmapTextures.size()) {
            return source;
        }
        const TextureEntry *atlas =
            textures.get(view.lightmapTextures[static_cast<size_t>(draw.lightmap)]);
        const MeshEntry *mesh = meshes.get(draw.mesh);
        if (atlas != nullptr && mesh != nullptr && mesh->uv1Address != 0) {
            source.slot = static_cast<int32_t>(atlas->slot);
            source.uv = mesh->uv1Address;
        }
        return source;
    };
    int64_t lightmapDraws = 0;
    int64_t lightmapAtlases = 0;
    if (lightmapsOn) {
        std::vector<int32_t> slots;
        for (const MeshDraw &draw : view.list.draws) {
            const LightmapSource source = lightmapOf(draw);
            if (source.slot >= 0) {
                ++lightmapDraws;
                if (std::find(slots.begin(), slots.end(), source.slot) == slots.end()) {
                    slots.push_back(source.slot);
                }
            }
        }
        lightmapAtlases = static_cast<int64_t>(slots.size());
    }
    lightmapDrawsThisFrame = lightmapDraws;
    lightmapAtlasesThisFrame = lightmapAtlases;
    // Task 10.2: the record of one instance; nothing in it depends on the camera
    const auto makeRecord = [&](const MeshDraw &draw, uint32_t material, bool viewModel) {
        DrawGpu record{};
        std::memcpy(record.model, draw.model, sizeof(record.model));
        std::memcpy(record.previousModel, previousModelOf(draw), sizeof(record.previousModel));
        const glm::mat3 normalMatrix = glm::inverseTranspose(glm::mat3(glm::make_mat4(draw.model)));
        for (int column = 0; column < 3; ++column) {
            std::memcpy(record.normalMatrix + column * 4, &normalMatrix[column][0],
                        3 * sizeof(float));
        }
        record.material = material;
        record.flags = (draw.axisColors ? DRAW_GPU_FLAG_AXIS_COLORS : 0u) |
                       (viewModel ? DRAW_GPU_FLAG_VIEW_MODEL : 0u);
        record.pickId = draw.pickId;
        const LightmapSource lightmap = lightmapOf(draw);
        record.lightmap = lightmap.slot;
        record.lightmapUv = lightmap.uv;
        std::memcpy(record.lightmapScaleOffset, draw.lightmapScaleOffset,
                    sizeof(record.lightmapScaleOffset));
        return record;
    };
    // render.gpu_scene: the draw buffer is a persistent instance table (record i =
    // view.list.draws[i], whatever the draw order of the passes) and only the records that differ
    // from this frame slot's copy are written; off: every frame rebuilds it in draw order.
    const bool gpuScene = view.gpuScene;
    const size_t instanceCount = view.list.draws.size();
    const bool bufferIsNew =
        ensure(frame.drawBuffer, frame.drawCapacity,
               (gpuScene ? instanceCount : wanted + shadowCasters.size()) * sizeof(DrawGpu),
               64 * sizeof(DrawGpu), &frame.drawAddress, "draws");
    auto *records = static_cast<DrawGpu *>(device->mappedData(frame.drawBuffer));
    if (!gpuScene || bufferIsNew) {
        frame.instanceMirror.clear();
        frame.instanceValid.clear();
    }
    if (gpuScene) {
        STOK_PROFILE_ZONE("update instances");
        frame.instanceMirror.resize(instanceCount);
        frame.instanceValid.resize(instanceCount, 0);
        VmaAllocation allocation = nullptr;
        {
            std::lock_guard lock(gpu.resourceMutex);
            allocation = gpu.buffers.get(frame.drawBuffer)->allocation;
        }
        constexpr size_t NO_RUN = ~static_cast<size_t>(0);
        size_t runStart = NO_RUN;
        const auto endRun = [&](size_t end) {
            if (runStart != NO_RUN) {
                std::lock_guard lock(gpu.resourceMutex);
                vmaFlushAllocation(gpu.allocator, allocation, runStart * sizeof(DrawGpu),
                                   (end - runStart) * sizeof(DrawGpu));
                runStart = NO_RUN;
            }
        };
        for (size_t i = 0; i < instanceCount; ++i) {
            const MeshDraw &draw = view.list.draws[i];
            uint32_t materialIndex = 0;
            if (!draw.material.isNull()) {
                if (const MaterialEntry *material = materials.get(draw.material)) {
                    materialIndex = material->index; // a destroyed handle fails the verify of the
                                                     // passes below when the draw is used
                }
            }
            const bool viewModel = isViewModel(draw) && (draw.flags & DRAW_SHADOW_ONLY) == 0;
            const uint32_t flags = (draw.axisColors ? DRAW_GPU_FLAG_AXIS_COLORS : 0u) |
                                   (viewModel ? DRAW_GPU_FLAG_VIEW_MODEL : 0u);
            DrawGpu &mirror = frame.instanceMirror[i];
            const LightmapSource lightmap = lightmapOf(draw);
            if (frame.instanceValid[i] != 0 && mirror.material == materialIndex &&
                mirror.flags == flags && mirror.pickId == draw.pickId &&
                mirror.lightmap == lightmap.slot && mirror.lightmapUv == lightmap.uv &&
                std::memcmp(mirror.lightmapScaleOffset, draw.lightmapScaleOffset,
                            sizeof(mirror.lightmapScaleOffset)) == 0 &&
                std::memcmp(mirror.model, draw.model, sizeof(mirror.model)) == 0 &&
                std::memcmp(mirror.previousModel, previousModelOf(draw),
                            sizeof(mirror.previousModel)) == 0) {
                endRun(i);
                continue;
            }
            mirror = makeRecord(draw, materialIndex, viewModel);
            frame.instanceValid[i] = 1;
            records[i] = mirror;
            if (runStart == NO_RUN) {
                runStart = i;
            }
            ++instancesUpdated;
        }
        endRun(instanceCount);
        instancesTotal = static_cast<int64_t>(instanceCount);
        instancesUploadedBytes = instancesUpdated * static_cast<int64_t>(sizeof(DrawGpu));
    }

    // Task 5.2: the lit view sorts the draws (opaque and masked by pipeline, then front to back;
    // blend after them, back to front); the unlit views keep the order they were given (the old
    // goldens). The draw buffer is filled in the sorted order below.
    const bool lit = !unlitDebugView(view.debugView);
    const bool overdrawView = view.debugView == DebugView::Overdraw;
    struct Candidate {
        const MeshDraw *draw;
        PreparedDraw entry;
        uint32_t material;
        bool blend;
        bool doubleSided;
        float distanceSquared; // from the camera to the origin of the draw
        uint32_t slot;         // the draw's position in the render list
    };
    std::vector<Candidate> candidates;
    std::vector<Candidate> viewModelCandidates;
    candidates.reserve(wanted);
    // Task 10.3: the camera frustum as six planes (a, b, c, d: inside when a x + b y + c z + d >=
    // 0), from the rows of the view-projection (reversed-Z, depth 0..1: inside is -w <= x <= w, -w
    // <= y <= w, 0 <= z <= w). Not normalised; a plane without a normal (an infinite far plane)
    // keeps everything.
    float frustum[6][4];
    {
        const float *m =
            view.list.camera
                .viewProjection; // column-major: row r is m[r], m[4 + r], m[8 + r], m[12 + r]
        const auto row = [&](int r, int c) { return m[c * 4 + r]; };
        for (int c = 0; c < 4; ++c) {
            frustum[0][c] = row(3, c) + row(0, c);
            frustum[1][c] = row(3, c) - row(0, c);
            frustum[2][c] = row(3, c) + row(1, c);
            frustum[3][c] = row(3, c) - row(1, c);
            frustum[4][c] = row(2, c);
            frustum[5][c] = row(3, c) - row(2, c);
        }
    }
    const auto outsideFrustum = [&](const MeshDraw &draw, const MeshEntry &mesh) {
        const float *model = draw.model;
        float center[3];
        float axes[3][3]; // the half extents of the box, rotated and scaled by the matrix
        for (int i = 0; i < 3; ++i) {
            const float e = 0.5f * (mesh.boundsMax[i] - mesh.boundsMin[i]);
            for (int k = 0; k < 3; ++k) {
                axes[i][k] = model[i * 4 + k] * e;
            }
        }
        for (int k = 0; k < 3; ++k) {
            center[k] = model[12 + k];
            for (int i = 0; i < 3; ++i) {
                center[k] += model[i * 4 + k] * 0.5f * (mesh.boundsMin[i] + mesh.boundsMax[i]);
            }
        }
        for (const float *plane : frustum) {
            const float distance =
                plane[0] * center[0] + plane[1] * center[1] + plane[2] * center[2] + plane[3];
            float reach = 0.0f;
            for (int i = 0; i < 3; ++i) {
                reach += std::fabs(plane[0] * axes[i][0] + plane[1] * axes[i][1] +
                                   plane[2] * axes[i][2]);
            }
            if (distance + reach < -1e-4f) {
                return true;
            }
        }
        return false;
    };
    // Task 10.5: the level of detail of a colour draw. Screen-space error of a level = its
    // object-space error, scaled by the model, over the distance to the nearest point of the draw's
    // bounding sphere, times the pixels of one unit at distance 1.
    const float *viewProjectionData = view.list.camera.viewProjection;
    const float pixelsAtOne = 0.5f * static_cast<float>(sceneHeight) *
                              std::sqrt(viewProjectionData[1] * viewProjectionData[1] +
                                        viewProjectionData[5] * viewProjectionData[5] +
                                        viewProjectionData[9] * viewProjectionData[9]);
    const float lodBudget = std::exp2(view.lodBias);
    lodTriangles = lodTriangles0 = lodReduced = 0;
    const auto chooseLod = [&](const MeshDraw &draw, const MeshEntry &mesh, uint32_t *firstIndex,
                               uint32_t *indexCount) {
        if (draw.lodCount == 0 || draw.skinMatrices != nullptr) {
            return;
        }
        const uint32_t count = std::min(draw.lodCount, MESH_MAX_EXTRA_LODS);
        uint32_t level = 0;
        if (view.lodForce >= 0) {
            level = std::min(static_cast<uint32_t>(view.lodForce), count);
        } else {
            const float *model = draw.model;
            float scale = 0.0f;
            for (int column = 0; column < 3; ++column) {
                scale = std::max(scale, std::sqrt(model[column * 4] * model[column * 4] +
                                                  model[column * 4 + 1] * model[column * 4 + 1] +
                                                  model[column * 4 + 2] * model[column * 4 + 2]));
            }
            float center[3];
            for (int k = 0; k < 3; ++k) {
                center[k] = model[12 + k];
                for (int i = 0; i < 3; ++i) {
                    center[k] += model[i * 4 + k] * 0.5f * (mesh.boundsMin[i] + mesh.boundsMax[i]);
                }
            }
            float radius = 0.0f;
            for (int i = 0; i < 3; ++i) {
                const float half = 0.5f * (mesh.boundsMax[i] - mesh.boundsMin[i]);
                radius += half * half;
            }
            radius = std::sqrt(radius) * scale;
            const float offset[3] = {center[0] - view.list.camera.position[0],
                                     center[1] - view.list.camera.position[1],
                                     center[2] - view.list.camera.position[2]};
            const float distance = std::max(
                std::sqrt(offset[0] * offset[0] + offset[1] * offset[1] + offset[2] * offset[2]) -
                    radius,
                1e-3f);
            for (uint32_t candidate = 1; candidate <= count; ++candidate) {
                if (draw.lods[candidate - 1].error * scale * pixelsAtOne / distance <= lodBudget) {
                    level = candidate;
                } else {
                    break;
                }
            }
        }
        if (level == 0) {
            return;
        }
        const MeshLod &lod = draw.lods[level - 1];
        STOK_VERIFY(
            lod.firstIndex <= mesh.indexCount &&
                lod.indexCount <= mesh.indexCount - lod.firstIndex && lod.indexCount % 3 == 0,
            "MeshDraw LOD range {}+{} is outside the mesh '{}' ({} indices) or not whole triangles",
            lod.firstIndex, lod.indexCount, mesh.name, mesh.indexCount);
        *firstIndex = lod.firstIndex;
        *indexCount = lod.indexCount;
    };
    drawsVisible = drawsCulled = 0;
    for (const MeshDraw &draw : view.list.draws) {
        const bool viewModelDraw = isViewModel(draw) && (draw.flags & DRAW_SHADOW_ONLY) == 0;
        if (!viewModelDraw && !inColourPass(draw)) {
            continue;
        }
        const MeshEntry *mesh = meshes.get(draw.mesh);
        STOK_VERIFY(mesh != nullptr, "RenderView::meshes holds a null or destroyed mesh handle");
        const uint32_t drawCount =
            draw.indexCount != 0 ? draw.indexCount : mesh->indexCount - draw.firstIndex;
        STOK_VERIFY(draw.firstIndex <= mesh->indexCount &&
                        drawCount <= mesh->indexCount - draw.firstIndex && drawCount % 3 == 0,
                    "MeshDraw index range {}+{} is outside the mesh '{}' ({} indices) or not whole "
                    "triangles",
                    draw.firstIndex, drawCount, mesh->name, mesh->indexCount);
        uint32_t useFirst = draw.firstIndex;
        uint32_t useCount = drawCount;
        if (!viewModelDraw) {
            chooseLod(draw, *mesh, &useFirst, &useCount);
            lodTriangles0 += drawCount / 3;
            lodTriangles += useCount / 3;
            lodReduced += useCount != drawCount ? 1 : 0;
        }
        uint32_t materialIndex = 0;
        if (!draw.material.isNull()) {
            const MaterialEntry *material = materials.get(draw.material);
            STOK_VERIFY(material != nullptr, "MeshDraw holds a destroyed material handle");
            materialIndex = material->index;
        }
        if (gpuCullWanted && !viewModelDraw && draw.skinMatrices == nullptr &&
            (materialRecords[materialIndex].info[0] & MATERIAL_FLAG_BLEND) == 0) {
            // the compute pass tests it and draws it from an indirect list (when the bucket table
            // has room)
            const VkBuffer indexBuffer = arena.buffer(mesh->geometry);
            const bool doubleSided =
                (materialRecords[materialIndex].info[0] & MATERIAL_FLAG_DOUBLE_SIDED) != 0;
            uint32_t bucket = 0;
            while (bucket < buckets.size() && (buckets[bucket].indexBuffer != indexBuffer ||
                                               buckets[bucket].doubleSided != doubleSided)) {
                ++bucket;
            }
            if (bucket == buckets.size() && buckets.size() < GpuCulling::MAX_BUCKETS) {
                buckets.push_back({indexBuffer, doubleSided, 0});
            }
            if (bucket < buckets.size()) {
                CullSource source{};
                for (int axis = 0; axis < 3; ++axis) {
                    source.boundsCenter[axis] =
                        0.5f * (mesh->boundsMin[axis] + mesh->boundsMax[axis]);
                    source.boundsExtent[axis] =
                        0.5f * (mesh->boundsMax[axis] - mesh->boundsMin[axis]);
                }
                source.vertices = mesh->vertexAddress;
                source.indexCount = useCount;
                source.firstIndex = useFirst + mesh->indexBase;
                source.vertexOffset = draw.vertexOffset;
                source.bucket = bucket;
                if (meshletsWanted) {
                    if (mesh->cpuIndices.empty()) {
                        meshletsOk = false; // a skinned mesh or one made before the device was
                                            // known: this frame stays indexed
                    } else {
                        const MeshletStore::Range range = meshlets.range(
                            mesh->meshletId, useFirst, useCount, mesh->cpuIndices.data(),
                            mesh->cpuPositions.data(), mesh->vertexCount);
                        source.meshletFirst = range.first;
                        source.meshletCount = range.count;
                        meshletsOk = meshletsOk && range.count != 0;
                    }
                }
                culling.set(static_cast<uint32_t>(&draw - view.list.draws.data()), source);
                if (motionThisFrame &&
                    std::memcmp(draw.model, previousModelOf(draw), sizeof(draw.model)) != 0) {
                    PreparedDraw moving; // Task 11.1: drawn into the motion vectors from the CPU
                                         // (no culling: few draws move)
                    moving.mesh = mesh;
                    moving.indexCount = useCount;
                    moving.firstIndex = useFirst + mesh->indexBase;
                    moving.vertexOffset = draw.vertexOffset;
                    moving.vertexAddress = mesh->vertexAddress;
                    moving.indexBuffer = indexBuffer;
                    moving.recordIndex = static_cast<uint32_t>(&draw - view.list.draws.data());
                    moving.doubleSided = doubleSided;
                    moving.moving = true;
                    movingDraws.push_back(moving);
                }
                ++buckets[bucket].capacity;
                ++gpuCullInstances;
                continue;
            }
        }
        if (view.cull && !viewModelDraw && draw.skinMatrices == nullptr &&
            outsideFrustum(draw, *mesh)) {
            ++drawsCulled;
            continue;
        }
        if (view.captureVisible) {
            cpuVisible[static_cast<size_t>(&draw - view.list.draws.data())] = 1;
        }
        PreparedDraw entry;
        entry.mesh = mesh;
        entry.indexCount = useCount;
        entry.firstIndex = useFirst + mesh->indexBase;
        entry.vertexOffset = draw.vertexOffset;
        entry.vertexAddress = mesh->vertexAddress;
        entry.skinFirstVertex = skinFor(draw, mesh);
        entry.indexBuffer = arena.buffer(mesh->geometry);
        const uint32_t materialFlags = materialRecords[materialIndex].info[0];
        entry.doubleSided = (materialFlags & MATERIAL_FLAG_DOUBLE_SIDED) != 0;
        entry.viewModel = viewModelDraw;
        entry.moving = motionThisFrame && (materialFlags & MATERIAL_FLAG_BLEND) == 0 &&
                       (viewModelDraw || draw.skinMatrices != nullptr ||
                        std::memcmp(draw.model, previousModelOf(draw), sizeof(draw.model)) != 0);
        drawsVisible += viewModelDraw ? 0 : 1;
        const float offset[3] = {draw.model[12] - view.list.camera.position[0],
                                 draw.model[13] - view.list.camera.position[1],
                                 draw.model[14] - view.list.camera.position[2]};
        (viewModelDraw ? viewModelCandidates : candidates)
            .push_back({&draw, entry, materialIndex,
                        lit && (overdrawView || (materialFlags & MATERIAL_FLAG_BLEND) != 0),
                        (materialFlags & MATERIAL_FLAG_DOUBLE_SIDED) != 0,
                        offset[0] * offset[0] + offset[1] * offset[1] + offset[2] * offset[2],
                        static_cast<uint32_t>(&draw - view.list.draws.data())});
    }
    const auto sortCandidates = [](std::vector<Candidate> &list) {
        std::stable_sort(list.begin(), list.end(), [](const Candidate &a, const Candidate &b) {
            if (a.blend != b.blend) {
                return !a.blend; // blend last
            }
            if (a.blend) {
                return a.distanceSquared > b.distanceSquared; // back to front
            }
            if (a.doubleSided != b.doubleSided) {
                return !a.doubleSided; // pipeline, then front to back
            }
            return a.distanceSquared < b.distanceSquared;
        });
    };
    if (lit) {
        STOK_PROFILE_ZONE("sort draws");
        sortCandidates(candidates);
        sortCandidates(viewModelCandidates);
    }

    drawsOpaque = drawsBlend = 0;
    // Task 5.3: with the pre-pass the opaque and masked draws are drawn depth-only first and then
    // lit with EQUAL; blend draws are never in it
    prepassThisFrame =
        lit && !overdrawView && view.depthPrepass &&
        (gpuCullInstances > 0 || std::any_of(candidates.begin(), candidates.end(),
                                             [](const Candidate &c) { return !c.blend; }));
    const auto appendCandidate = [&](const Candidate &candidate, bool viewModel) {
        PreparedDraw entry = candidate.entry;
        const int doubleSided = candidate.doubleSided ? 1 : 0;
        entry.pipeline =
            lit ? litPipelines[candidate.blend ? 1 : 0][doubleSided]
                : (view.debugView == DebugView::Wireframe
                       ? meshWireframePipeline
                       : (candidate.doubleSided ? meshPipelineDoubleSided : meshPipeline));
        if (prepassThisFrame && !candidate.blend && !viewModel) {
            entry.pipeline = litEqualPipelines[doubleSided];
            entry.depthPipeline = depthPipelines[doubleSided];
        }
        if (viewModel) {
            ++viewModelDraws;
        } else {
            (candidate.blend ? drawsBlend : drawsOpaque) += 1;
        }
        entry.recordIndex = gpuScene ? candidate.slot : static_cast<uint32_t>(prepared.size());
        prepared.push_back(entry);
        if (!gpuScene) {
            records[entry.recordIndex] = makeRecord(*candidate.draw, candidate.material, viewModel);
            ++instancesUpdated;
        }
    };
    for (const Candidate &candidate : candidates) {
        appendCandidate(candidate, false);
    }
    viewModelBase = prepared.size();
    for (const Candidate &candidate : viewModelCandidates) {
        appendCandidate(candidate, true);
    }
    shadowDrawBase = static_cast<uint32_t>(prepared.size());
    if (gpuCullInstances > 0) {
        uint32_t capacities[GpuCulling::MAX_BUCKETS];
        for (size_t i = 0; i < buckets.size(); ++i) {
            capacities[i] = buckets[i].capacity;
        }
        occlusionThisFrame =
            view.occlusion && prepassThisFrame && hiz.created() && hiz.levels() != 0;
        if (meshletsWanted) {
            std::string meshletError;
            if (!meshlets.flush(&meshletError)) {
                STOK_LOG_ERROR(Render, "cannot upload the meshlets, drawing indexed: {}",
                               meshletError);
                meshletsOk = false;
            }
        }
        meshletsThisFrame = meshletsWanted && meshletsOk && prepassThisFrame &&
                            meshlets.address() != 0 && meshletDepthPipelines[0] != VK_NULL_HANDLE;
        culling.finish(capacities, static_cast<uint32_t>(buckets.size()), view.captureVisible,
                       occlusionThisFrame, meshletsThisFrame);
        gpuCullThisFrame = true;
        drawsOpaque += gpuCullInstances; // (drawn if visible)
    }
    if (!gpuScene) { // the casters follow the colour draws; with render.gpu_scene they use the
                     // records of the instances
        for (size_t i = 0; i < casterSources.size(); ++i) {
            const MeshDraw &draw = *casterSources[i].draw;
            DrawGpu record{};
            record.lightmap = -1; // (shadow passes never read it)
            std::memcpy(record.model, draw.model, sizeof(record.model));
            record.material = casterSources[i].material;
            shadowCasters[i].recordIndex = shadowDrawBase + static_cast<uint32_t>(i);
            records[shadowCasters[i].recordIndex] = record;
            ++instancesUpdated;
        }
        flush(frame.drawBuffer, (prepared.size() + casterSources.size()) * sizeof(DrawGpu));
        instancesTotal = instancesUpdated;
        instancesUploadedBytes = instancesUpdated * static_cast<int64_t>(sizeof(DrawGpu));
    }

    if (const uint64_t skinnedBase = skinning.finish(gpu.currentSlot); skinnedBase != 0) {
        for (std::vector<PreparedDraw> *list : {&prepared, &shadowCasters}) {
            for (PreparedDraw &entry : *list) {
                if (entry.skinFirstVertex >= 0) {
                    entry.vertexAddress =
                        skinnedBase +
                        static_cast<uint64_t>(entry.skinFirstVertex) * Skinning::VERTEX_BYTES;
                }
            }
        }
    }

    for (const PreparedDraw &entry :
         prepared) { // Task 11.1 (after the skinned vertex addresses are known)
        if (entry.moving) {
            movingDraws.push_back(entry);
        }
    }

    // Task 10.2: the vertex stage multiplies the model with the camera's viewProjection, so every
    // view (lit or not) has a scene record. Task 11.1: with the jitter, the projection moves by a
    // sub-pixel offset in NDC: x' = x + jitter.x * w (the same for both cameras).
    const auto writeViewMatrices = [&](SceneGpu *scene) {
        const auto jittered = [&](const float *source, float *out) {
            std::copy(source, source + 16, out);
            for (int column = 0; column < 4; ++column) {
                out[column * 4 + 0] += jitterNdc[0] * source[column * 4 + 3];
                out[column * 4 + 1] += jitterNdc[1] * source[column * 4 + 3];
            }
        };
        jittered(view.list.camera.viewProjection, scene->viewProjection);
        jittered(view.list.viewModel.viewProjection, scene->viewModelViewProjection);
        std::copy(view.list.camera.viewProjection, view.list.camera.viewProjection + 16,
                  scene->viewProjectionNoJitter);
        std::copy(view.list.camera.previousViewProjection,
                  view.list.camera.previousViewProjection + 16, scene->previousViewProjection);
        std::copy(view.list.viewModel.viewProjection, view.list.viewModel.viewProjection + 16,
                  scene->viewModelNoJitter);
        std::copy(view.list.viewModel.previousViewProjection,
                  view.list.viewModel.previousViewProjection + 16, scene->viewModelPrevious);
        scene->jitter[0] = jitterNdc[0];
        scene->jitter[1] = jitterNdc[1];
    };
    if (!lit) {
        ensure(frame.sceneBuffer, frame.sceneCapacity, sizeof(SceneGpu),
               sizeof(SceneGpu) + 16 * sizeof(LightGpu), &frame.sceneAddress, "scene");
        auto *scene = static_cast<SceneGpu *>(device->mappedData(frame.sceneBuffer));
        *scene = {};
        writeViewMatrices(scene);
        flush(frame.sceneBuffer, sizeof(SceneGpu));
    }
    if (lit) {
        litThisFrame = true;
        STOK_PROFILE_ZONE("upload lights");
        // the scene record and the lights, read by the lit shader
        const size_t count = std::min<size_t>(view.list.lights.size(), lightLimit(view));
        lightsDropped += static_cast<int64_t>(view.list.lights.size() - count);
        lightsShaded += static_cast<int64_t>(count);
        const size_t decalCount = decalSelected.size();
        // Task 11.8a: the probes the shader applies: the first ones of the list that are baked (a
        // probe not baked yet, or waiting for the assets, is skipped)
        std::array<uint32_t, ReflectionProbes::MAX_PROBES> probeSelected;
        size_t probeCount = 0;
        if ((view.reflectionProbes || view.debugView == DebugView::Reflections) &&
            probes.created()) {
            const size_t total = view.list.reflectionProbes.size();
            probeSubmittedThisFrame = static_cast<uint32_t>(total);
            const size_t limit = std::min<size_t>(total, ReflectionProbes::MAX_PROBES);
            const float *vp = view.list.camera.viewProjection;
            const bool perspective = std::abs(vp[3]) + std::abs(vp[7]) + std::abs(vp[11]) > 1e-6f;
            for (size_t i = 0; i < limit && perspective; ++i) {
                if (probeSlots[i].baked && probeSlots[i].id == view.list.reflectionProbes[i].id) {
                    probeSelected[probeCount++] = static_cast<uint32_t>(i);
                }
            }
            probeDroppedThisFrame = static_cast<uint32_t>(total - probeCount);
        }
        // Task 11.10: the fog is on when the clusters are there (a perspective camera) and the
        // volume has a usable depth range; the fog boxes follow the probes
        float fogNearFar[2] = {0.0f, 0.0f};
        const bool fogOn = fogWanted && clustersThisFrame && !fogFailed;
        if (fogOn) {
            fogNearFar[0] = clusterRange[0];
            fogNearFar[1] = std::min(std::max(view.fogMaxDistance, 1.0f), clusterRange[1]);
        }
        const bool fogRangeOk = fogOn && fogNearFar[1] > 1.5f * fogNearFar[0];
        const size_t fogVolumeCountNow =
            fogRangeOk ? std::min<size_t>(view.list.fogVolumes.size(), MAX_FOG_VOLUMES) : 0;
        const uint64_t fogBytesOffset = sizeof(SceneGpu) + count * sizeof(LightGpu) +
                                        decalCount * sizeof(DecalGpu) +
                                        probeCount * sizeof(ProbeGpu);
        const uint64_t bytes = fogBytesOffset + fogVolumeCountNow * sizeof(FogVolumeGpu);
        ensure(frame.sceneBuffer, frame.sceneCapacity, bytes,
               sizeof(SceneGpu) + 16 * sizeof(LightGpu), &frame.sceneAddress, "scene");
        auto *scene = static_cast<SceneGpu *>(device->mappedData(frame.sceneBuffer));
        *scene = {};
        writeViewMatrices(scene);
        std::copy(view.list.camera.position, view.list.camera.position + 3, scene->cameraExposure);
        scene->cameraExposure[3] = view.exposure;
        std::copy(view.list.ambient, view.list.ambient + 3, scene->ambient);
        {
            STOK_PROFILE_ZONE("environment");
            envThisFrame = view.environment;
            if (envThisFrame.mode == EnvironmentMode::Hdri && envFailed != nullptr &&
                envThisFrame.hdri == envFailed) {
                envThisFrame.mode = EnvironmentMode::Off; // this image failed to load: do not retry
                                                          // (and wait for the GPU) every frame
            }
            iblThisFrame = environment.needsCompute(envThisFrame);
            std::string envError;
            if (iblThisFrame && !environment.prepare(envThisFrame, &envError)) {
                STOK_LOG_ERROR(Render, "environment: {}; lighting with the constant ambient",
                               envError);
                envFailed = envThisFrame.hdri;
                envThisFrame.mode = EnvironmentMode::Off;
                iblThisFrame = environment.needsCompute(envThisFrame);
            }
            scene->iblParams[0] = view.environment.intensity;
            scene->iblParams[1] =
                Environment::effectiveMode(envThisFrame) != EnvironmentMode::Off ? 1.0f : 0.0f;
            scene->iblParams[2] = static_cast<float>(Environment::SPECULAR_MIPS - 1);
        }
        scene->counts[0] = static_cast<uint32_t>(count);
        // Task 11.7: GTAO needs the pre-pass depth and a perspective camera; the positions are
        // rebuilt with the inverse of the matrix the depth was drawn with (with the jitter), so the
        // result matches the lit shader's pixel
        if (gtao.created() && prepassThisFrame &&
            (view.gtao || view.debugView == DebugView::Gtao)) {
            const float *vp = view.list.camera.viewProjection;
            const bool perspective = std::abs(vp[3]) + std::abs(vp[7]) + std::abs(vp[11]) > 1e-6f;
            glm::dmat4 matrix(1.0);
            for (int i = 0; i < 16; ++i) {
                matrix[i / 4][i % 4] = static_cast<double>(scene->viewProjection[i]);
            }
            const glm::dmat4 inverse = glm::inverse(matrix);
            const double c = inverse[3][3]; // 1 / (clip w) = c + e * depth, and clip w is the
                                            // distance in front of the camera
            const double e = inverse[2][3];
            if (perspective && std::abs(e) > 1e-12 && std::isfinite(c) && std::isfinite(e)) {
                const auto unproject = [&](double x, double y, double d) {
                    const glm::dvec4 h = inverse * glm::dvec4(x, y, d, 1.0);
                    return glm::dvec3(h) / h.w;
                };
                const double t = 1.0 / (c + 0.5 * e);
                const double tanHalf =
                    glm::length(unproject(0.0, 1.0, 0.5) - unproject(0.0, 0.0, 0.5)) /
                    t; // vertical half angle
                const float radius = std::clamp(view.gtaoRadius, 0.05f, 5.0f);
                const float falloffRange = 0.615f * radius;
                Gtao::Push &push = gtaoPush;
                push = {};
                for (int column = 0; column < 4; ++column) {
                    for (int row = 0; row < 4; ++row) {
                        push.invViewProj[column * 4 + row] =
                            static_cast<float>(inverse[column][row]);
                    }
                }
                push.cameraRadius[0] = view.list.camera.position[0];
                push.cameraRadius[1] = view.list.camera.position[1];
                push.cameraRadius[2] = view.list.camera.position[2];
                push.cameraRadius[3] = radius;
                push.focal = static_cast<float>(0.5 * static_cast<double>(sceneHeight) / tanHalf);
                push.power = std::clamp(view.gtaoIntensity, 0.1f, 4.0f);
                push.noise =
                    taaThisFrame
                        ? static_cast<float>(jitterIndex % 16) / 16.0f
                        : 0.0f; // TAA averages the noise away; without it the pattern stays
                push.falloffMul = -1.0f / falloffRange;
                push.falloffAdd = radius * (1.0f - 0.615f) / falloffRange + 1.0f;
                push.beta = static_cast<float>(1.0 / e);
                push.alpha = static_cast<float>(-c / e);
                push.fullWidth = sceneWidth;
                push.fullHeight = sceneHeight;
                push.halfWidth = std::max((sceneWidth + 1) / 2, 1u);
                push.halfHeight = std::max((sceneHeight + 1) / 2, 1u);
                gtaoThisFrame = true;
                scene->gtaoInfo[0] = 1;
            }
        }
        // Task 11.8b: SSR needs the pre-pass depth, a perspective camera and environment lighting;
        // the pyramid and the history are made the first time
        if (!ssrFailed && prepassThisFrame && (view.ssr || view.debugView == DebugView::Ssr) &&
            scene->iblParams[1] > 0.5f) {
            const float *vp = view.list.camera.viewProjection;
            const bool perspective = std::abs(vp[3]) + std::abs(vp[7]) + std::abs(vp[11]) > 1e-6f;
            glm::dmat4 matrix(1.0);
            for (int i = 0; i < 16; ++i) {
                matrix[i / 4][i % 4] = static_cast<double>(scene->viewProjection[i]);
            }
            const glm::dmat4 inverse = glm::inverse(matrix);
            const double c = inverse[3][3]; // 1 / (clip w) = c + e * depth
            const double e = inverse[2][3];
            if (perspective && std::abs(e) > 1e-12 && std::isfinite(c) && std::isfinite(e)) {
                if (!ssr.created()) {
                    std::string error;
                    if (!ssr.create(*device, *vfs, &error) ||
                        !ssr.resize(sceneWidth, sceneHeight, depthView, hdrView, &error)) {
                        STOK_LOG_ERROR(Render, "screen-space reflections are off: {}", error);
                        ssr.destroy();
                        ssrFailed = true;
                    } else {
                        ssrHistoryValid = false;
                        writeSsrDescriptors();
                    }
                }
                if (ssr.created()) {
                    ssrSteps = std::clamp<uint32_t>(view.ssrMaxSteps, 4, 256);
                    scene->ssrParams[0] = static_cast<float>(ssrSteps);
                    scene->ssrParams[1] = std::clamp(view.ssrThickness, 0.01f, 10.0f);
                    scene->ssrParams[2] = std::clamp(view.ssrIntensity, 0.0f, 4.0f);
                    scene->ssrParams[3] = static_cast<float>(
                        jitterIndex); // TAA averages the noise away; without it the pattern stays
                    scene->ssrDepth[0] = static_cast<float>(c);
                    scene->ssrDepth[1] = static_cast<float>(e);
                    scene->ssrDepth[2] = static_cast<float>(ssr.pyramidLevels());
                    scene->ssrDepth[3] = static_cast<float>(ssr.historyLevels());
                    scene->ssrInfo[0] = 1;
                    scene->ssrInfo[1] = (ssrHistoryValid && !view.resetHistory) ? 1u : 0u;
                    scene->ssrInfo[2] = ssr.width();
                    scene->ssrInfo[3] = ssr.height();
                    std::memcpy(scene->ssrReproject, velocityReproject,
                                sizeof(scene->ssrReproject));
                    ssrScale = 1.0f / std::max(scene->cameraExposure[3], 1e-6f);
                    ssrThisFrame = true;
                }
            }
        }
        if (clustersThisFrame) {
            clusterLightCount = (lightsClusteredThisFrame || fogWanted)
                                    ? static_cast<uint32_t>(count)
                                    : 0u; // the pass lists lights only when a shader reads them
            if (lightsClusteredThisFrame) {
                ++clusterFrames;
            }
            scene->clusterGrid[0] = LightClusters::TILES_X;
            scene->clusterGrid[1] = LightClusters::TILES_Y;
            scene->clusterGrid[2] = LightClusters::SLICES;
            scene->clusterGrid[3] =
                (lightsClusteredThisFrame ? 1u : 0u) | (decalCount > 0 ? 2u : 0u);
            scene->clusterParams[0] = clusterRange[0];
            scene->clusterParams[1] = clusterRange[1];
            scene->clusterParams[2] = static_cast<float>(LightClusters::SLICES) /
                                      std::log(clusterRange[1] / clusterRange[0]);
            scene->clusterParams[3] = static_cast<float>(LightClusters::MAX_PER_CLUSTER);
            scene->clusterCounts = clusterAddresses.counts;
            scene->clusterIndices = clusterAddresses.indices;
            if (decalCount > 0) {
                STOK_PROFILE_ZONE("upload decals");
                auto *decalRecords =
                    reinterpret_cast<DecalGpu *>(reinterpret_cast<uint8_t *>(scene) +
                                                 sizeof(SceneGpu) + count * sizeof(LightGpu));
                size_t written = 0;
                for (const uint32_t index : decalSelected) {
                    const RenderDecal &decal = view.list.decals[index];
                    const MaterialEntry *material =
                        materials.get(decal.material.isNull() ? decalMaterial : decal.material);
                    if (material == nullptr) {
                        material = materials.get(decalMaterial); // a destroyed handle shows the
                                                                 // bullet hole rather than nothing
                    }
                    if (material == nullptr) {
                        ++decalDroppedThisFrame;
                        continue;
                    }
                    DecalGpu &out = decalRecords[written++];
                    out = {};
                    glm::mat4 model;
                    std::memcpy(&model[0][0], decal.model, sizeof(decal.model));
                    const glm::mat4 inverse = glm::inverse(model);
                    std::memcpy(out.worldToDecal, &inverse[0][0], sizeof(out.worldToDecal));
                    for (int axis = 0; axis < 3; ++axis) {
                        const glm::vec3 direction = glm::normalize(glm::vec3(model[axis]));
                        float *axisOut = axis == 0 ? out.axisX : axis == 1 ? out.axisY : out.axisZ;
                        axisOut[0] = direction.x;
                        axisOut[1] = direction.y;
                        axisOut[2] = direction.z;
                    }
                    const glm::vec3 half = 0.5f * glm::vec3(glm::length(glm::vec3(model[0])),
                                                            glm::length(glm::vec3(model[1])),
                                                            glm::length(glm::vec3(model[2])));
                    out.sphere[0] = model[3].x;
                    out.sphere[1] = model[3].y;
                    out.sphere[2] = model[3].z;
                    out.sphere[3] = glm::length(half);
                    std::copy(decal.color, decal.color + 4, out.color);
                    out.params[0] = std::cos(std::clamp(decal.fadeAngle, 0.05f, 3.1f));
                    out.params[1] = std::max(decal.fadeDistance, 0.1f);
                    out.params[2] = decal.normalStrength;
                    out.info[0] = material->index;
                }
                decalCountThisFrame = static_cast<uint32_t>(written);
                scene->decalInfo[0] = decalCountThisFrame;
                scene->decalInfo[1] = LightClusters::MAX_DECALS_PER_CLUSTER;
                scene->decalCounts = clusterAddresses.decalCounts;
                scene->decalIndices = clusterAddresses.decalIndices;
                scene->decals = frame.sceneAddress + sizeof(SceneGpu) + count * sizeof(LightGpu);
                ++decalFrames;
                decalsShaded += static_cast<int64_t>(written);
                decalsDropped += static_cast<int64_t>(decalDroppedThisFrame);
                decalsThisFrame = written > 0;
                if (written == 0) {
                    scene->clusterGrid[3] &= ~2u;
                }
            }
        }
        if (probeCount > 0) {
            STOK_PROFILE_ZONE("upload probes");
            auto *probeRecords = reinterpret_cast<ProbeGpu *>(
                reinterpret_cast<uint8_t *>(scene) + sizeof(SceneGpu) + count * sizeof(LightGpu) +
                decalCount * sizeof(DecalGpu));
            for (size_t k = 0; k < probeCount; ++k) {
                const RenderReflectionProbe &probe = view.list.reflectionProbes[probeSelected[k]];
                ProbeGpu &out = probeRecords[k];
                out = {};
                std::copy(probe.position, probe.position + 3, out.centerBlend);
                out.centerBlend[3] = std::max(probe.blendDistance, 0.0f);
                std::copy(probe.extents, probe.extents + 3, out.extentsImportance);
                out.extentsImportance[3] = static_cast<float>(probe.importance);
                out.info[0] = probeSelected[k];
            }
            scene->probeInfo[0] = static_cast<uint32_t>(probeCount);
            scene->probes = frame.sceneAddress + sizeof(SceneGpu) + count * sizeof(LightGpu) +
                            decalCount * sizeof(DecalGpu);
            probeCountThisFrame = static_cast<uint32_t>(probeCount);
            probesThisFrame = true;
            ++probeFrames;
        }
        if (fogRangeOk) {
            STOK_PROFILE_ZONE("fog setup");
            if (!fog.created()) {
                std::string error;
                device->waitIdle(); // the descriptor set of the lit shader is updated below
                if (!fog.create(*device, *vfs, shadowArrayView, shadowSampler,
                                environment.irradianceCube(), environment.sampler(), &error)) {
                    STOK_LOG_ERROR(Render, "volumetric fog is off: {}", error);
                    fog.destroy();
                    fogFailed = true;
                } else {
                    fogState = {};
                    fogHistoryValid = false;
                    writeFogDescriptor();
                }
            }
            if (fog.created()) {
                const float ratio = std::log(fogNearFar[1] / fogNearFar[0]);
                scene->fogRange[0] = fogNearFar[0];
                scene->fogRange[1] = fogNearFar[1];
                scene->fogRange[2] = static_cast<float>(Fog::DEPTH) / ratio;
                scene->fogRange[3] = ratio / static_cast<float>(Fog::DEPTH);
                scene->fogParams[0] = std::max(view.fogDensity, 0.0f);
                scene->fogParams[1] = view.fogHeight;
                scene->fogParams[2] = std::max(view.fogHeightFalloff, 0.0f);
                scene->fogParams[3] = std::clamp(view.fogAnisotropy, -0.95f, 0.95f);
                for (int c = 0; c < 3; ++c) {
                    scene->fogColor[c] = std::clamp(view.fogColor[c], 0.0f, 1.0f);
                }
                glm::dmat4 matrix(1.0);
                for (int i = 0; i < 16; ++i) {
                    matrix[i / 4][i % 4] = static_cast<double>(scene->viewProjectionNoJitter[i]);
                }
                const glm::dmat4 inverse = glm::inverse(matrix);
                for (int column = 0; column < 4; ++column) {
                    for (int row = 0; row < 4; ++row) {
                        scene->fogInverse[column * 4 + row] =
                            static_cast<float>(inverse[column][row]);
                    }
                }
                auto *fogRecords = reinterpret_cast<FogVolumeGpu *>(
                    reinterpret_cast<uint8_t *>(scene) + fogBytesOffset);
                uint32_t written = 0;
                for (size_t k = 0; k < fogVolumeCountNow; ++k) {
                    const RenderFogVolume &volume = view.list.fogVolumes[k];
                    glm::mat4 model;
                    std::memcpy(&model[0][0], volume.model, sizeof(volume.model));
                    const glm::vec3 size(glm::length(glm::vec3(model[0])),
                                         glm::length(glm::vec3(model[1])),
                                         glm::length(glm::vec3(model[2])));
                    if (!(size.x > 1e-4f && size.y > 1e-4f && size.z > 1e-4f) ||
                        !(volume.density > 0.0f)) {
                        continue;
                    }
                    FogVolumeGpu &out = fogRecords[written++];
                    out = {};
                    const glm::mat4 toBox = glm::inverse(model);
                    std::memcpy(out.worldToBox, &toBox[0][0], sizeof(out.worldToBox));
                    out.sizeBlend[0] = size.x;
                    out.sizeBlend[1] = size.y;
                    out.sizeBlend[2] = size.z;
                    out.sizeBlend[3] = std::max(volume.blendDistance, 0.0f);
                    std::copy(volume.color, volume.color + 3, out.colorDensity);
                    out.colorDensity[3] = volume.density;
                }
                scene->fogVolumes = frame.sceneAddress + fogBytesOffset;
                scene->fogInfo[0] = 1;
                scene->fogInfo[1] = written;
                scene->fogInfo[2] = static_cast<uint32_t>(count);
                fogVolumeCount = written;
                fogNear = fogNearFar[0];
                fogFar = fogNearFar[1];
                fogPush.lightCount = static_cast<uint32_t>(count);
                fogPush.jitter = halton(static_cast<uint32_t>(frames % 16) + 1, 3) - 0.5f;
                fogPush.historyWeight = (fogHistoryValid && !view.resetHistory) ? 0.9f : 0.0f;
                fogThisFrame = true;
            }
        }
        bool haveCascades = false;
        if (shadowLight >= 0) {
            STOK_PROFILE_ZONE("shadow cascades");
            const RenderLight &sun = view.list.lights[static_cast<size_t>(shadowLight)];
            ShadowCascadeInput input;
            std::copy(view.list.camera.viewProjection, view.list.camera.viewProjection + 16,
                      input.viewProjection);
            std::copy(view.list.camera.position, view.list.camera.position + 3,
                      input.cameraPosition);
            std::copy(sun.direction, sun.direction + 3, input.lightDirection);
            input.mapSize = shadowSize;
            input.distance = view.shadow.distance;
            input.splitLambda = view.shadow.splitLambda;
            input.stabilize = view.shadow.stabilize;
            input.casterMargin = std::max(50.0f, view.shadow.distance);
            std::string why;
            haveCascades = computeShadowCascades(input, &cascades, &why);
            if (!haveCascades && !shadowWarned) {
                shadowWarned = true;
                STOK_LOG_WARN(Render, "no shadows: {}", why);
            }
        }
        if (haveCascades) {
            std::copy(cascades.cameraForward, cascades.cameraForward + 3, scene->cameraForward);
            scene->cameraForward[3] = cascades.splitFar[cascades.count - 1];
            scene->shadowParams[0] = view.shadow.normalBiasTexels;
            scene->shadowParams[1] = view.shadow.depthBiasMeters;
            scene->shadowParams[2] = static_cast<float>(std::clamp(view.shadow.pcfRadius, 0, 3));
            scene->shadowParams[3] = 1.0f / static_cast<float>(shadowSize);
            for (uint32_t c = 0; c < MAX_SHADOW_CASCADES; ++c) {
                const uint32_t from = std::min(c, cascades.count - 1);
                scene->cascadeSplits[c] =
                    c < cascades.count ? cascades.splitFar[c] : scene->cameraForward[3];
                scene->cascadeTexel[c] = cascades.texelWorld[from];
                scene->cascadeDepthRange[c] = cascades.depthRange[from];
                std::copy(cascades.viewProjection[from], cascades.viewProjection[from] + 16,
                          scene->cascadeViewProjection[c]);
            }
            shadowsThisFrame = true;
            shadowCascadeCount = cascades.count;
            shadowCasterCount = static_cast<int64_t>(shadowCasters.size());
        }
        if (atlasWanted) {
            const uint32_t tilesPerRow = atlasSize / atlasTile;
            scene->atlasParams[0] = static_cast<float>(tilesPerRow);
            scene->atlasParams[1] = 1.0f / static_cast<float>(tilesPerRow);
            scene->atlasParams[2] = 1.0f / static_cast<float>(atlasSize);
            scene->atlasParams[3] = static_cast<float>(atlasTile);
            scene->shadowParams[0] = view.shadow.normalBiasTexels;
            scene->shadowParams[1] = view.shadow.depthBiasMeters;
            scene->shadowParams[2] = static_cast<float>(std::clamp(view.shadow.pcfRadius, 0, 3));
            for (size_t t = 0; t < atlasPlan.tiles.size(); ++t) {
                std::copy(atlasPlan.tiles[t].viewProjection, atlasPlan.tiles[t].viewProjection + 16,
                          scene->atlasViewProjection[t]);
            }
            atlasThisFrame = true;
            for (const AtlasLightPlan &lightPlan : atlasPlan.lights) {
                atlasLightCount += lightPlan.tileCount != 0 ? 1 : 0;
            }
            shadowCasterCount = static_cast<int64_t>(shadowCasters.size());
        }
        auto *gpuLights = reinterpret_cast<LightGpu *>(scene + 1);
        for (size_t i = 0; i < count; ++i) {
            const RenderLight &light = view.list.lights[i];
            LightGpu out{};
            std::copy(light.position, light.position + 3, out.positionRange);
            out.positionRange[3] = light.range;
            glm::vec3 direction(light.direction[0], light.direction[1], light.direction[2]);
            direction = glm::dot(direction, direction) > 1e-12f ? glm::normalize(direction)
                                                                : glm::vec3(0.0f, -1.0f, 0.0f);
            std::memcpy(out.direction, &direction[0], 3 * sizeof(float));
            for (int c = 0; c < 3; ++c) {
                out.radiance[c] = light.color[c] * light.intensity;
            }
            const float outer = glm::radians(std::clamp(light.outerConeDegrees, 0.1f, 89.9f));
            const float inner =
                std::min(glm::radians(std::max(light.innerConeDegrees, 0.0f)), outer);
            out.spot[0] = 1.0f / std::max(0.001f, std::cos(inner) - std::cos(outer));
            out.spot[1] = -std::cos(outer) * out.spot[0];
            out.info[0] = light.type == LightType::Directional ? LIGHT_GPU_DIRECTIONAL
                          : light.type == LightType::Spot      ? LIGHT_GPU_SPOT
                                                               : LIGHT_GPU_POINT;
            out.info[1] = haveCascades && static_cast<int>(i) == shadowLight ? 1u : 0u;
            gpuLights[i] = out;
        }
        if (atlasWanted) {
            for (size_t k = 0; k < atlasLightIndex.size(); ++k) {
                const AtlasLightPlan &lightPlan = atlasPlan.lights[k];
                if (lightPlan.tileCount != 0 && atlasLightIndex[k] < count) {
                    LightGpu &out = gpuLights[atlasLightIndex[k]];
                    out.info[1] = 2;
                    out.info[2] = lightPlan.firstTile;
                    out.info[3] = lightPlan.tileCount;
                }
            }
        }
        flush(frame.sceneBuffer, bytes);

        if (view.countOverdraw) { // one zeroed uint per frame slot; read back when the slot is
                                  // prepared again
            uint64_t capacity = frame.overdrawBuffer.isNull() ? 0 : 256;
            ensure(frame.overdrawBuffer, capacity, 256, 256, &frame.overdrawAddress, "overdraw");
            *static_cast<uint32_t *>(device->mappedData(frame.overdrawBuffer)) = 0;
            flush(frame.overdrawBuffer, sizeof(uint32_t));
            frame.overdrawPending = true;
            countingThisFrame = true;
        }
    }

    // Task 11.6 (decision 097): GPU particles. Nothing is created until a lit view with a
    // perspective camera has an emitter; after that the pool is simulated while there are emitters
    // or particles in flight, and forgotten (restarts empty) when the view stops asking.
    {
        const float *vp =
            view.list.camera.viewProjection; // an orthographic view has w = 1 whatever the
                                             // position: row 3 is (0, 0, 0, 1)
        const bool perspective = std::abs(vp[3]) + std::abs(vp[7]) + std::abs(vp[11]) > 1e-6f;
        const bool particlesWanted = (view.particles || view.debugView == DebugView::Particles) &&
                                     litThisFrame && perspective && !particlesFailed;
        const size_t emitters = std::min<size_t>(view.list.particles.size(), MAX_PARTICLE_EMITTERS);
        if (particlesWanted && !particles.created() && emitters > 0 && !particleEffects.empty()) {
            std::string error;
            if (!particles.create(*device, *vfs, HDR_VK_FORMAT, &error) ||
                !particles.setDepth(depthView, &error)) {
                STOK_LOG_ERROR(Render, "particles are off: {}", error);
                particles.destroy();
                particlesFailed = true;
            } else {
                particles.setEffects(particleEffects);
            }
        }
        if (particles.created()) {
            const bool run = particlesWanted && (emitters > 0 || particles.busy());
            particleEmittersThisFrame = run ? static_cast<uint32_t>(emitters) : 0u;
            if (particles.prepare(gpu.currentSlot, run,
                                  std::clamp<uint32_t>(view.particleCapacity,
                                                       Particles::MIN_CAPACITY,
                                                       Particles::MAX_CAPACITY),
                                  view.particleDeltaSeconds, view.list.particles.first(emitters))) {
                particlesThisFrame = particles.active();
                particleDebugThisFrame = view.debugView == DebugView::Particles;
                particleFrames += particlesThisFrame ? 1 : 0;
            } else {
                STOK_LOG_ERROR(Render, "particles are off: the pool cannot be made");
                particlesFailed = true;
            }
        }
    }
}

void Renderer::Impl::destroyFrameData() {
    for (FrameData &frame : frameData) {
        device->destroyBuffer(frame.materialBuffer);
        device->destroyBuffer(frame.drawBuffer);
        device->destroyBuffer(frame.sceneBuffer);
        device->destroyBuffer(frame.overdrawBuffer);
        frame = {};
    }
}

uint32_t Renderer::Impl::takeSlot() {
    for (size_t i = 0;
         i < retiredSlots.size();) { // the frames that could read a retired slot are done
        if (frames >= retiredSlots[i].second + 2) {
            freeSlots.push_back(retiredSlots[i].first);
            retiredSlots.erase(retiredSlots.begin() + static_cast<std::ptrdiff_t>(i));
        } else {
            ++i;
        }
    }
    if (!freeSlots.empty()) {
        const uint32_t slot = freeSlots.back();
        freeSlots.pop_back();
        return slot;
    }
    return nextSlot < MAX_TEXTURES + FALLBACK_TEXTURES
               ? nextSlot++
               : UINT32_MAX; // UINT32_MAX: the table is full of live and not yet reusable slots
}

void Renderer::Impl::destroyTextureObjects(TextureEntry &texture) {
    GpuDevice::Impl &gpu = gpuInternal(*device);
    if (texture.view != VK_NULL_HANDLE) {
        vkDestroyImageView(gpu.device.device, texture.view, nullptr);
    }
    device->destroyImage(texture.image);
}

TextureHandle Renderer::createTexture(const TextureData &data, const std::string &name,
                                      std::string *error) {
    STOK_PROFILE_ZONE("Renderer createTexture");
    if (impl_->quadPipeline == VK_NULL_HANDLE) {
        fail(error, std::format("cannot create texture '{}': the renderer has no texture pipeline "
                                "(RendererConfig::vfs is not set)",
                                name));
        return {};
    }
    if (data.width == 0 || data.height == 0) {
        fail(error, std::format("cannot create texture '{}': the size is {}x{}", name, data.width,
                                data.height));
        return {};
    }
    const bool compressed = gpuFormatIsCompressed(data.format);
    if (data.format != GpuFormat::Rgba8Srgb && data.format != GpuFormat::Rgba8Unorm &&
        !compressed) {
        fail(error, std::format("cannot create texture '{}': format {} is not supported (use "
                                "rgba8_srgb, rgba8_unorm or a BC format)",
                                name, gpuFormatName(data.format)));
        return {};
    }
    if (compressed && data.mipLevels == 0) {
        fail(error, std::format("cannot create texture '{}': {} data needs a precomputed mip chain "
                                "(TextureData::mipLevels >= 1)",
                                name, gpuFormatName(data.format)));
        return {};
    }
    if (compressed && (data.width % 4 != 0 || data.height % 4 != 0)) {
        fail(error, std::format("cannot create texture '{}': {} needs a width and height that are "
                                "multiples of 4 (got {}x{})",
                                name, gpuFormatName(data.format), data.width, data.height));
        return {};
    }
    if (data.mipLevels > GpuDevice::mipLevelCount(data.width, data.height)) {
        fail(error,
             std::format("cannot create texture '{}': {} mip levels do not fit {}x{} (at most {})",
                         name, data.mipLevels, data.width, data.height,
                         GpuDevice::mipLevelCount(data.width, data.height)));
        return {};
    }
    const uint32_t levels =
        data.mipLevels != 0
            ? data.mipLevels
            : (data.generateMips ? GpuDevice::mipLevelCount(data.width, data.height) : 1);
    const uint64_t expected =
        data.mipLevels != 0
            ? gpuImageChainBytes(data.format, data.width, data.height, data.mipLevels)
            : static_cast<uint64_t>(data.width) * data.height * 4;
    if (data.pixels.size() != expected) {
        fail(error, std::format("cannot create texture '{}': {}x{} {} with {} mip level(s) needs "
                                "{} bytes of pixels, got {}",
                                name, data.width, data.height, gpuFormatName(data.format), levels,
                                expected, data.pixels.size()));
        return {};
    }
    if (impl_->userTextureCount() >= static_cast<int64_t>(MAX_TEXTURES)) {
        fail(error, std::format("cannot create texture '{}': the limit of {} textures is reached",
                                name, MAX_TEXTURES));
        return {};
    }

    GpuDevice &device = *impl_->device;
    GpuDevice::Impl &gpu = gpuInternal(device);
    GpuImageDesc imageDesc;
    imageDesc.width = data.width;
    imageDesc.height = data.height;
    imageDesc.mipLevels = levels;
    imageDesc.format = data.format;
    imageDesc.usage =
        GpuImageUsage::Sampled | GpuImageUsage::TransferDst | GpuImageUsage::TransferSrc;
    imageDesc.tag = GpuMemoryTag::Texture;
    imageDesc.name = "texture." + name;
    std::string message;
    TextureEntry entry;
    entry.name = name;
    entry.width = data.width;
    entry.height = data.height;
    entry.mipLevels = imageDesc.mipLevels;
    entry.srgb = data.format == GpuFormat::Rgba8Srgb || data.format == GpuFormat::Bgra8Srgb ||
                 data.format == GpuFormat::Bc1Srgb || data.format == GpuFormat::Bc3Srgb ||
                 data.format == GpuFormat::Bc7Srgb;
    entry.image = device.createImage(imageDesc, &message);
    const bool uploaded =
        !entry.image.isNull() &&
        (data.mipLevels != 0
             ? device.uploadMipChain(entry.image, data.pixels.data(), data.pixels.size(), &message)
             : device.uploadToImage(entry.image, data.pixels.data(), data.pixels.size(),
                                    data.generateMips, &message));
    if (!uploaded) {
        device.destroyImage(entry.image);
        fail(error, std::format("cannot create texture '{}': {}", name, message));
        return {};
    }

    VkImage image = VK_NULL_HANDLE;
    {
        std::lock_guard lock(gpu.resourceMutex);
        image = gpu.images.get(entry.image)->image;
    }
    VkImageViewCreateInfo viewInfo{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    viewInfo.image = image;
    viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
    viewInfo.format = gpuFormatToVk(data.format);
    viewInfo.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, imageDesc.mipLevels, 0, 1};
    if (vkCreateImageView(gpu.device.device, &viewInfo, nullptr, &entry.view) != VK_SUCCESS) {
        impl_->destroyTextureObjects(entry); // nothing has been drawn with it
        fail(error, std::format("cannot create texture '{}': no image view", name));
        return {};
    }
    entry.slot = impl_->takeSlot();
    if (entry.slot == UINT32_MAX) {
        impl_->destroyTextureObjects(entry); // nothing has been drawn with it
        fail(error, std::format("cannot create texture '{}': every slot of the texture table is "
                                "used or waits for the GPU (retry after a frame)",
                                name));
        return {};
    }
    gpu.setObjectName(VK_OBJECT_TYPE_IMAGE_VIEW, reinterpret_cast<uint64_t>(entry.view),
                      "texture." + name + ".view");
    VkDescriptorImageInfo imageInfo{};
    imageInfo.imageView = entry.view;
    imageInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = impl_->textureSet;
    write.dstArrayElement = entry.slot;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    write.pImageInfo = &imageInfo;
    vkUpdateDescriptorSets(gpu.device.device, 1, &write, 0, nullptr);

    STOK_LOG_INFO(Render, "texture '{}': {}x{} {}, {} mip level(s)", name, data.width, data.height,
                  gpuFormatName(data.format), imageDesc.mipLevels);
    return impl_->textures.create(std::move(entry));
}

bool Renderer::destroyTexture(TextureHandle texture) {
    STOK_PROFILE_ZONE("Renderer destroyTexture");
    const TextureEntry *entry = impl_->textures.get(texture);
    if (entry == nullptr) {
        return false;
    }
    GpuDevice::Impl &gpu = gpuInternal(*impl_->device);
    VkDevice vkDevice = gpu.device.device;
    const VkImageView view = entry->view;
    impl_->retiredSlots.emplace_back(entry->slot, impl_->frames);
    gpu.defer([vkDevice, view]() {
        vkDestroyImageView(vkDevice, view, nullptr);
    }); // frames in flight may still read it
    impl_->device->retireImage(entry->image);
    return impl_->textures.destroy(texture);
}

uint64_t Renderer::uiTextureId(TextureHandle texture) const {
    const TextureEntry *entry = impl_->textures.get(texture);
    return entry == nullptr
               ? 0
               : (static_cast<uint64_t>(entry->slot) + 1) | (entry->srgb ? (1ull << 32) : 0ull);
}

int64_t Renderer::textureCount() const {
    return impl_->userTextureCount();
}

int64_t Renderer::Impl::userTextureCount() const {
    return static_cast<int64_t>(textures.size()) -
           (fallbackWhite.isNull() ? 0 : static_cast<int64_t>(FALLBACK_TEXTURES));
}

bool Renderer::readLastCapture(ImageRgba8 *out, std::string *error) {
    STOK_PROFILE_ZONE("Renderer readLastCapture");
    STOK_ASSERT(out != nullptr, "readLastCapture needs an output image");
    if (!impl_->captureRecorded) {
        return fail(error,
                    "no frame was rendered with captureForReadback, there is nothing to read back");
    }
    GpuDevice &device = *impl_->device;
    device.waitIdle();
    const void *mapped = device.mappedData(impl_->readback);
    STOK_ASSERT(mapped != nullptr, "the readback buffer must be mapped");
    {
        GpuDevice::Impl &gpu = gpuInternal(device);
        std::lock_guard lock(gpu.resourceMutex);
        vmaInvalidateAllocation(gpu.allocator, gpu.buffers.get(impl_->readback)->allocation, 0,
                                VK_WHOLE_SIZE);
    }
    out->width = impl_->width;
    out->height = impl_->height;
    out->pixels.resize(static_cast<size_t>(impl_->width) * impl_->height * 4);
    std::memcpy(out->pixels.data(), mapped, out->pixels.size());
    ++impl_->captures;
    return true;
}

bool Renderer::readLastVisible(std::vector<uint8_t> *flags, std::string *error) {
    STOK_PROFILE_ZONE("Renderer readLastVisible");
    STOK_ASSERT(flags != nullptr, "readLastVisible needs an output vector");
    if (!impl_->captureVisibleThisFrame) {
        return fail(error, "the last frame was not rendered with RenderView::captureVisible");
    }
    impl_->device->waitIdle();
    *flags = impl_->cpuVisible;
    std::vector<uint8_t> gpuFlags;
    if (impl_->gpuCullThisFrame && impl_->culling.readFlags(impl_->preparedSlot, &gpuFlags)) {
        for (size_t i = 0; i < flags->size() && i < gpuFlags.size(); ++i) {
            (*flags)[i] |= gpuFlags[i];
        }
    }
    return true;
}

bool Renderer::readLastHdrCapture(std::vector<float> *rgba, std::string *error) {
    STOK_PROFILE_ZONE("Renderer readLastHdrCapture");
    STOK_ASSERT(rgba != nullptr, "readLastHdrCapture needs an output vector");
    if (!impl_->captureRecorded) {
        return fail(error,
                    "no frame was rendered with captureForReadback, there is nothing to read back");
    }
    GpuDevice &device = *impl_->device;
    device.waitIdle();
    const void *mapped = device.mappedData(impl_->hdrReadback);
    STOK_ASSERT(mapped != nullptr, "the HDR readback buffer must be mapped");
    {
        GpuDevice::Impl &gpu = gpuInternal(device);
        std::lock_guard lock(gpu.resourceMutex);
        vmaInvalidateAllocation(gpu.allocator, gpu.buffers.get(impl_->hdrReadback)->allocation, 0,
                                VK_WHOLE_SIZE);
    }
    const size_t count = static_cast<size_t>(impl_->width) * impl_->height * 4;
    rgba->resize(count);
    const uint16_t *halves = static_cast<const uint16_t *>(mapped);
    for (size_t i = 0; i < count; ++i) {
        (*rgba)[i] = halfToFloat(halves[i]);
    }
    return true;
}

bool Renderer::readPostImage(PostImage image, uint32_t mip, std::vector<float> *rgba,
                             uint32_t *width, uint32_t *height, std::string *error) {
    STOK_PROFILE_ZONE("Renderer readPostImage");
    STOK_ASSERT(rgba != nullptr && width != nullptr && height != nullptr,
                "readPostImage needs output arguments");
    if (!impl_->post.created()) {
        return fail(error, "the renderer has no post chain (RendererConfig::vfs is not set)");
    }
    return impl_->post.readImage(image, mip, rgba, width, height, error);
}

bool Renderer::readEnvironmentMap(EnvironmentMap map, uint32_t mip, std::vector<float> *rgba,
                                  uint32_t *size, std::string *error) {
    STOK_PROFILE_ZONE("Renderer readEnvironmentMap");
    STOK_ASSERT(rgba != nullptr && size != nullptr, "readEnvironmentMap needs output arguments");
    return impl_->environment.readMap(map, mip, rgba, size, error);
}

void Renderer::requestProbeBake(uint32_t id) {
    if (id == 0xFFFFFFFFu) {
        impl_->probeRequestAll = true;
    } else {
        impl_->probeRequested.push_back(id);
    }
}

bool Renderer::readProbeMap(uint32_t slot, uint32_t mip, std::vector<float> *rgba, uint32_t *size,
                            std::string *error) {
    STOK_PROFILE_ZONE("Renderer readProbeMap");
    STOK_ASSERT(rgba != nullptr && size != nullptr, "readProbeMap needs output arguments");
    if (!impl_->probes.created()) {
        return fail(error, "no reflection probe was baked yet");
    }
    return impl_->probes.readMap(slot, mip, rgba, size, error);
}

uint32_t Renderer::width() const {
    return impl_->width;
}
uint32_t Renderer::height() const {
    return impl_->height;
}
int64_t Renderer::framesRendered() const {
    return impl_->frames;
}
int64_t Renderer::capturesTaken() const {
    return impl_->captures;
}
int64_t Renderer::drawCallsTotal() const {
    return impl_->drawCalls;
}
int64_t Renderer::trianglesDrawnTotal() const {
    return impl_->trianglesDrawn;
}

void Renderer::reportStats(FrameStats &stats) const {
    stats.setCounter("render.frames", impl_->frames);
    stats.setCounter("render.width", impl_->width);
    stats.setCounter("render.height", impl_->height);
    stats.setCounter("render.captures", impl_->captures);
    stats.setCounter("render.resizes", impl_->resizes);
    stats.setCounter("render.drawCalls", impl_->drawCalls);
    stats.setCounter("render.meshes", static_cast<int64_t>(impl_->meshes.size()));
    stats.setCounter("render.triangles", impl_->trianglesDrawn);
    stats.setCounter("render.textures", impl_->userTextureCount());
    stats.setCounter("render.quads", impl_->quadsDrawn);
    stats.setCounter("render.debugLines", impl_->debugLinesDrawn);
    stats.setCounter("render.debugLineBytes", impl_->debugLineBytes);
    stats.setCounter("render.lights", impl_->lightsSubmitted);
    stats.setCounter("render.targetBytes",
                     static_cast<int64_t>(impl_->device->imageBytes(impl_->target)));
    stats.setCounter("render.depthBytes",
                     static_cast<int64_t>(impl_->device->imageBytes(impl_->depth)));
    stats.setCounter("render.hdrBytes",
                     static_cast<int64_t>(impl_->device->imageBytes(impl_->hdr)));
    stats.setCounter("render.ui", impl_->imgui != nullptr ? 1 : 0);
    stats.setCounter("render.uiDraws", impl_->uiDraws);
    stats.setCounter("render.uiVertices", impl_->uiVertices);
    stats.setCounter("render.uiLayerDraws", impl_->layerDraws);
    stats.setCounter("render.uiLayerVertices", impl_->layerVertices);
    stats.setCounter("render.materials", static_cast<int64_t>(impl_->materials.size()));
    int64_t materialBytes = 0;
    int64_t drawBytes = 0;
    int64_t sceneBytes = 0;
    for (const Impl::FrameData &frame : impl_->frameData) {
        materialBytes += static_cast<int64_t>(impl_->device->bufferBytes(frame.materialBuffer));
        drawBytes += static_cast<int64_t>(impl_->device->bufferBytes(frame.drawBuffer));
        sceneBytes += static_cast<int64_t>(impl_->device->bufferBytes(frame.sceneBuffer));
    }
    stats.setCounter("render.materialBufferBytes", materialBytes);
    stats.setCounter("render.drawBufferBytes", drawBytes);
    stats.setCounter("render.skin.instances",
                     impl_->skinning.instances()); // Task 7.8c: deformed mesh copies this frame
    stats.setCounter("render.skin.vertices", impl_->skinning.vertices());
    stats.setCounter("render.skin.joints", impl_->skinning.joints());
    stats.setCounter("render.skin.bytes", static_cast<int64_t>(impl_->skinning.bytes()));
    stats.setCounter("render.sceneBufferBytes", sceneBytes);
    stats.setCounter("render.meshArena.chunks", impl_->arena.chunks());
    stats.setCounter("render.meshArena.bytes", impl_->arena.bytes());
    stats.setCounter("render.meshArena.usedBytes", impl_->arena.usedBytes());
    stats.setCounter("render.meshArena.blocks", impl_->arena.blocks());
    stats.setCounter("render.visible", impl_->drawsVisible);
    stats.setCounter("render.gpuCull.instances",
                     impl_->gpuCullInstances); // tested on the GPU this frame
    stats.setCounter("render.gpuCull.visible",
                     impl_->culling.created() ? impl_->culling.lastVisible()
                                              : 0); // drawn by the last finished frame of this slot
    stats.setCounter("render.gpuCull.buckets", static_cast<int64_t>(impl_->buckets.size()));
    stats.setCounter("render.gpuCull.bytes", static_cast<int64_t>(impl_->culling.bytes()));
    stats.setCounter("render.lod.triangles", impl_->lodTriangles);
    stats.setCounter("render.lod.triangles0", impl_->lodTriangles0);
    stats.setCounter("render.lod.reduced", impl_->lodReduced);
    // Task 10.9: every pipeline is made at startup (cache:// warms it); only the lazy meshlet
    // pipelines can appear here, once
    stats.setCounter("render.pipelines.createdInFrame",
                     impl_->device->pipelineStats().created - impl_->pipelinesAtFrameStart);
    stats.setCounter("render.meshlets", impl_->meshletsThisFrame ? 1 : 0);
    stats.setCounter("render.meshlets.count", impl_->meshlets.meshletCount());
    stats.setCounter("render.meshlets.bytes", static_cast<int64_t>(impl_->meshlets.bytes()));
    stats.setCounter("render.meshlets.uploads", impl_->meshlets.uploads());
    stats.setCounter("render.meshlets.tested", impl_->culling.created()
                                                   ? impl_->culling.lastMeshletsTested()
                                                   : 0); // last finished frame of this slot
    stats.setCounter("render.meshlets.culled",
                     impl_->culling.created() ? impl_->culling.lastMeshletsCulled() : 0);
    stats.setCounter("render.meshlets.triangles",
                     impl_->culling.created() ? impl_->culling.lastMeshletTriangles() : 0);
    stats.setCounter("render.occlusion", impl_->occlusionThisFrame ? 1 : 0);
    stats.setCounter("render.occlusion.occluded",
                     impl_->culling.created()
                         ? impl_->culling.lastOccluded()
                         : 0); // hidden by the pyramid in the last finished frame of this slot
    stats.setCounter("render.occlusion.pyramidBytes", static_cast<int64_t>(impl_->hiz.bytes()));
    stats.setCounter("render.motion.active", impl_->motionThisFrame ? 1 : 0); // Task 11.1
    stats.setCounter("render.motion.frames", impl_->motionFrames);
    stats.setCounter("render.motion.objects", impl_->motionObjects);
    stats.setCounter("render.motion.bytes", static_cast<int64_t>(impl_->motion.bytes()));
    stats.setCounter("render.jitter.active", impl_->jitterThisFrame ? 1 : 0);
    // Task 11.8b: the march is part of gpu.pass.scene.us; the pyramid and the history are
    // gpu.pass.ssr_hiz.us and gpu.pass.ssr_history.us (render.ssr.us = their sum)
    stats.setCounter("render.ssr.active", impl_->ssrThisFrame ? 1 : 0);
    stats.setCounter("render.ssr.frames", impl_->ssrFrames);
    stats.setCounter("render.ssr.bytes",
                     static_cast<int64_t>(impl_->ssr.created() ? impl_->ssr.bytes() : 0));
    stats.setCounter("render.ssr.maxSteps",
                     impl_->ssrThisFrame ? static_cast<int64_t>(impl_->ssrSteps) : 0);
    stats.setCounter("render.gtao.active",
                     impl_->gtaoThisFrame ? 1 : 0); // Task 11.7 (the pass time is gpu.pass.gtao.us)
    stats.setCounter("render.gtao.frames", impl_->gtaoFrames);
    stats.setCounter("render.gtao.bytes", static_cast<int64_t>(impl_->gtao.bytes()));
    stats.setCounter("render.gtao.radiusMm",
                     impl_->gtaoThisFrame ? std::llround(1000.0 * impl_->gtaoPush.cameraRadius[3])
                                          : 0);
    {
        int64_t gtaoUs = 0;
        for (const GpuPassTime &pass : impl_->device->passTimes()) {
            if (std::string_view(pass.name) == "gtao") {
                gtaoUs = static_cast<int64_t>(pass.lastMs * 1000.0);
            }
        }
        stats.setCounter("render.gtao.us", impl_->gtaoThisFrame ? gtaoUs : 0);
    }
    // Task 13.2b: depth of field and motion blur (gpu.pass.dof.us, gpu.pass.motion_blur.us)
    {
        int64_t dofUs = 0, blurUs = 0;
        for (const GpuPassTime &pass : impl_->device->passTimes()) {
            if (std::string_view(pass.name) == "dof") {
                dofUs = static_cast<int64_t>(pass.lastMs * 1000.0);
            } else if (std::string_view(pass.name) == "motion_blur") {
                blurUs = static_cast<int64_t>(pass.lastMs * 1000.0);
            }
        }
        stats.setCounter("render.dof.active", impl_->dofThisFrame ? 1 : 0);
        stats.setCounter("render.dof.frames", impl_->dofFrames);
        stats.setCounter("render.dof.us", impl_->dofThisFrame ? dofUs : 0);
        stats.setCounter("render.motion_blur.active", impl_->motionBlurThisFrame ? 1 : 0);
        stats.setCounter("render.motion_blur.frames", impl_->motionBlurFrames);
        stats.setCounter("render.motion_blur.us", impl_->motionBlurThisFrame ? blurUs : 0);
        stats.setCounter("render.camera_fx.bytes", static_cast<int64_t>(impl_->fx.bytes()));
    }
    // Task 11.10: volumetric fog (the passes are gpu.pass.fog_scatter.us and
    // gpu.pass.fog_integrate.us; render.fog.us is their sum)
    stats.setCounter("render.fog.active", impl_->fogThisFrame ? 1 : 0);
    stats.setCounter("render.fog.frames", impl_->fogFrames);
    stats.setCounter("render.fog.bytes",
                     static_cast<int64_t>(impl_->fog.created() ? impl_->fog.bytes() : 0));
    stats.setCounter("render.fog.volumes",
                     impl_->fogThisFrame ? static_cast<int64_t>(impl_->fogVolumeCount) : 0);
    stats.setCounter("render.fog.farMm",
                     impl_->fogThisFrame ? std::llround(1000.0 * impl_->fogFar) : 0);
    {
        int64_t fogUs = 0;
        for (const GpuPassTime &pass : impl_->device->passTimes()) {
            if (std::string_view(pass.name) == "fog_scatter" ||
                std::string_view(pass.name) == "fog_integrate") {
                fogUs += static_cast<int64_t>(pass.lastMs * 1000.0);
            }
        }
        stats.setCounter("render.fog.us", impl_->fogThisFrame ? fogUs : 0);
    }
    {
        int64_t ssrUs = 0;
        for (const GpuPassTime &pass : impl_->device->passTimes()) {
            if (std::string_view(pass.name) == "ssr_hiz" ||
                std::string_view(pass.name) == "ssr_history") {
                ssrUs += static_cast<int64_t>(pass.lastMs * 1000.0);
            }
        }
        stats.setCounter("render.ssr.us", impl_->ssrThisFrame ? ssrUs : 0);
    }
    stats.setCounter("render.taa.active", impl_->taaThisFrame ? 1 : 0); // Task 11.2
    stats.setCounter("render.taa.frames", impl_->taaFrames);
    stats.setCounter("render.taa.resets", impl_->taaResets);
    stats.setCounter("render.taa.bytes", static_cast<int64_t>(impl_->taa.bytes()));
    stats.setCounter("render.scale.permille",
                     impl_->width == 0
                         ? 1000
                         : std::llround(1000.0 * impl_->sceneWidth / impl_->width)); // Task 11.3
    stats.setCounter("render.scale.internalWidth", impl_->sceneWidth);
    stats.setCounter("render.scale.internalHeight", impl_->sceneHeight);
    stats.setCounter("render.scale.changes", impl_->scaleChanges);
    stats.setCounter("render.fsr.easu", impl_->upscaleThisFrame ? 1 : 0);
    stats.setCounter("render.fsr.rcas", impl_->rcasThisFrame ? 1 : 0);
    stats.setCounter("render.fsr.easuFrames", impl_->easuFrames);
    stats.setCounter("render.fsr.rcasFrames", impl_->rcasFrames);
    stats.setCounter("render.fsr.bytes", static_cast<int64_t>(impl_->fsr.bytes()));
    stats.setCounter("render.jitter.index",
                     impl_->jitterThisFrame ? static_cast<int64_t>(impl_->jitterIndex) : 0);
    stats.setCounter("render.culled", impl_->drawsCulled);
    stats.setCounter("render.instances.total", impl_->instancesTotal);
    stats.setCounter("render.instances.updated", impl_->instancesUpdated);
    stats.setCounter("render.instances.uploadedBytes", impl_->instancesUploadedBytes);
    stats.setCounter("render.lights.shaded", impl_->lightsShaded);
    stats.setCounter("render.lights.dropped", impl_->lightsDropped);
    // Task 11.4: the clustered lights. The counters are the GPU's, read when the frame slot is
    // prepared again (two frames late).
    stats.setCounter("render.clusters.active", impl_->clustersThisFrame ? 1 : 0);
    stats.setCounter("render.clusters.frames", impl_->clusterFrames);
    stats.setCounter("render.clusters.lights", static_cast<int64_t>(impl_->clusterLightCount));
    stats.setCounter("render.clusters.entries",
                     static_cast<int64_t>(impl_->clusters.lastCounters().entries));
    stats.setCounter("render.clusters.clustersLit",
                     static_cast<int64_t>(impl_->clusters.lastCounters().active));
    stats.setCounter("render.clusters.overflow",
                     static_cast<int64_t>(impl_->clusters.lastCounters().overflow));
    stats.setCounter("render.clusters.maxPerCluster",
                     static_cast<int64_t>(impl_->clusters.lastCounters().maxPerCluster));
    stats.setCounter("render.clusters.bytes", static_cast<int64_t>(impl_->clusters.bytes()));
    // Task 11.5: decals (decision 096). overflow/maxPerCluster/entries are the GPU's, two frames
    // late. Task 11.9c: lightmaps (decision 105)
    stats.setCounter("render.lightmaps.active", impl_->lightmapDrawsThisFrame > 0 ? 1 : 0);
    stats.setCounter("render.lightmaps.atlases", impl_->lightmapAtlasesThisFrame);
    stats.setCounter("render.lightmaps.draws", impl_->lightmapDrawsThisFrame);
    // Task 11.8a: reflection probes (decision 100). bakes/bakeMs are the work done at the start of
    // a frame, outside the frame's own cost.
    stats.setCounter("render.reflection_probes.active", impl_->probesThisFrame ? 1 : 0);
    stats.setCounter("render.reflection_probes.inUse",
                     static_cast<int64_t>(impl_->probeCountThisFrame));
    stats.setCounter("render.reflection_probes.submitted",
                     static_cast<int64_t>(impl_->probeSubmittedThisFrame));
    stats.setCounter("render.reflection_probes.dropped",
                     static_cast<int64_t>(impl_->probeDroppedThisFrame));
    stats.setCounter("render.reflection_probes.frames", impl_->probeFrames);
    stats.setCounter("render.reflection_probes.bakes", impl_->probeBakes);
    stats.setCounter("render.reflection_probes.bakeMs",
                     static_cast<int64_t>(std::llround(impl_->probeBakeMsLast)));
    stats.setCounter("render.reflection_probes.bakeMsTotal",
                     static_cast<int64_t>(std::llround(impl_->probeBakeMsTotal)));
    stats.setCounter("render.reflection_probes.bytes", static_cast<int64_t>(impl_->probes.bytes()));
    stats.setCounter("render.decals.active", impl_->decalsThisFrame ? 1 : 0);
    stats.setCounter("render.decals.count", static_cast<int64_t>(impl_->decalCountThisFrame));
    stats.setCounter("render.decals.submitted",
                     static_cast<int64_t>(impl_->decalSubmittedThisFrame));
    stats.setCounter("render.decals.dropped", static_cast<int64_t>(impl_->decalDroppedThisFrame));
    stats.setCounter("render.decals.frames", impl_->decalFrames);
    stats.setCounter("render.decals.shaded", impl_->decalsShaded);
    stats.setCounter("render.decals.droppedTotal", impl_->decalsDropped);
    stats.setCounter("render.decals.entries",
                     static_cast<int64_t>(impl_->clusters.lastCounters().decalEntries));
    stats.setCounter("render.decals.clustersHit",
                     static_cast<int64_t>(impl_->clusters.lastCounters().decalActive));
    stats.setCounter("render.decals.overflow",
                     static_cast<int64_t>(impl_->clusters.lastCounters().decalOverflow));
    stats.setCounter("render.decals.maxPerCluster",
                     static_cast<int64_t>(impl_->clusters.lastCounters().decalMaxPerCluster));
    // Task 11.6: GPU particles. alive/free/dropped/spawned are the GPU's own counts, two frames
    // late; expected is the CPU model's count for the same frame
    // (-1: an effect with a range of lifetimes is in the pool, the count is not exact then)
    {
        const Particles &particles = impl_->particles;
        const Particles::Counters &counters = particles.lastCounters();
        stats.setCounter("render.particles.active", impl_->particlesThisFrame ? 1 : 0);
        stats.setCounter("render.particles.created", particles.created() ? 1 : 0);
        stats.setCounter("render.particles.emitters",
                         static_cast<int64_t>(impl_->particleEmittersThisFrame));
        stats.setCounter("render.particles.effects",
                         static_cast<int64_t>(impl_->particleEffects.size()));
        stats.setCounter("render.particles.capacity", static_cast<int64_t>(particles.capacity()));
        stats.setCounter("render.particles.alive", static_cast<int64_t>(counters.alive));
        stats.setCounter("render.particles.expected", counters.valid ? counters.expected : -1);
        stats.setCounter("render.particles.free", static_cast<int64_t>(counters.free));
        stats.setCounter("render.particles.dropped", static_cast<int64_t>(counters.dropped));
        stats.setCounter("render.particles.spawned", static_cast<int64_t>(counters.spawned));
        stats.setCounter("render.particles.requested",
                         static_cast<int64_t>(particles.spawnRequested()));
        stats.setCounter("render.particles.capped", static_cast<int64_t>(particles.spawnCapped()));
        stats.setCounter("render.particles.frames", impl_->particleFrames);
        stats.setCounter("render.particles.spawnedTotal", particles.spawnedTotal());
        stats.setCounter("render.particles.bytes", static_cast<int64_t>(particles.bytes()));
    }
    stats.setCounter("render.draws.opaque", impl_->drawsOpaque);
    stats.setCounter("render.viewmodel.draws", impl_->viewModelDraws);
    stats.setCounter("render.draws.blend", impl_->drawsBlend);
    stats.setCounter("render.depth_prepass", impl_->prepassThisFrame ? 1 : 0);
    stats.setCounter("render.depthPrepass.draws", impl_->prepassDraws);
    stats.setCounter("render.overdraw.fragments", impl_->overdrawFragments);
    stats.setCounter("render.overdraw.pixels", static_cast<int64_t>(impl_->width) * impl_->height);
    stats.setCounter("render.shadow.cascades", impl_->shadowCascadeCount);
    stats.setCounter("render.shadow.casters", impl_->shadowCasterCount);
    stats.setCounter("render.shadow.draws", impl_->shadowDrawCalls);
    stats.setCounter("render.shadow.size", impl_->shadowSize);
    stats.setCounter("render.shadow.mapBytes", static_cast<int64_t>(impl_->shadowSize) *
                                                   impl_->shadowSize * 4 * MAX_SHADOW_CASCADES);
    stats.setCounter("render.shadow.atlas_lights", impl_->atlasLightCount);
    stats.setCounter("render.shadow.atlas_tiles",
                     static_cast<int64_t>(impl_->atlasPlan.tiles.size()));
    stats.setCounter("render.shadow.atlas_dropped", impl_->atlasDropped);
    stats.setCounter("render.shadow.atlas_draws", impl_->atlasDrawCalls);
    stats.setCounter("render.shadow.atlas_size", impl_->atlasSize);
    stats.setCounter("render.shadow.atlas_bytes",
                     static_cast<int64_t>(impl_->atlasSize) * impl_->atlasSize * 4);
    stats.setCounter("render.post.active", impl_->postThisFrame ? 1 : 0);
    stats.setCounter("render.post.frames", impl_->postFrames);
    stats.setCounter("render.post.bloom_levels", impl_->postThisFrame && impl_->postParams.bloom
                                                     ? impl_->post.bloomLevels()
                                                     : 0);
    stats.setCounter("render.post.auto_exposure",
                     impl_->postThisFrame && impl_->postParams.autoExposure ? 1 : 0);
    stats.setCounter("render.post.tonemap",
                     impl_->postThisFrame ? static_cast<int64_t>(impl_->postParams.tonemap) : 0);
    stats.setCounter("render.post.bytes", static_cast<int64_t>(impl_->post.bytes()));
    stats.setCounter("render.post.grading", impl_->postThisFrame && impl_->postParams.grading.enabled ? 1 : 0);
    stats.setCounter("render.post.grading_lut", impl_->postThisFrame && impl_->postParams.grading.enabled && impl_->postParams.grading.lut ? 1 : 0);
    stats.setCounter("render.post.lut_uploads", static_cast<int64_t>(impl_->post.lutUploads()));
    stats.setCounter("render.ibl.recomputes", impl_->environment.recomputes());
    stats.setCounter("render.ibl.bytes", static_cast<int64_t>(impl_->environment.bytes()));
    stats.setCounter("render.ibl.active",
                     Environment::effectiveMode(impl_->envThisFrame) != EnvironmentMode::Off ? 1
                                                                                             : 0);
    stats.setCounter("render.ibl.mode",
                     static_cast<int64_t>(Environment::effectiveMode(impl_->envThisFrame)));
    stats.setCounter("render.sky.draws", impl_->skyDraws);
    stats.setCounter("render.graph.passes", impl_->graphPasses);
    stats.setCounter("render.graph.barriers", impl_->graphBarriers);
    stats.setCounter("render.graph.transients", impl_->graphTransients);
    stats.setCounter("render.graph.culled", impl_->graphCulled);
}

const char *debugViewName(DebugView view) {
    static const char *const NAMES[] = {
        "none",          "normals",  "base_color",   "roughness", "metallic",    "ao",
        "emissive",      "cascades", "shadow_atlas", "overdraw",  "light_count", "wireframe",
        "lighting_only", "ibl_only", "depth",        "entity_id", "velocity",    "taa_rejection",
        "render_scale",  "clusters", "decals",       "particles", "gtao",        "reflections",
        "ssr",           "lightmap", "fog"};
    static_assert(std::size(NAMES) == static_cast<size_t>(DebugView::Count_));
    const size_t index = static_cast<size_t>(view);
    return index < std::size(NAMES) ? NAMES[index] : "?";
}

bool drawDebugViewWindow(DebugView *view) {
    STOK_ASSERT(view != nullptr, "drawDebugViewWindow needs a view");
    bool changed = false;
    ImGui::SetNextWindowPos(ImVec2(8.0f, 8.0f), ImGuiCond_FirstUseEver);
    ImGui::Begin("Render");
    if (ImGui::BeginCombo("Debug view", debugViewName(*view))) {
        for (int i = 0; i < static_cast<int>(DebugView::Count_); ++i) {
            const bool selected = i == static_cast<int>(*view);
            if (ImGui::Selectable(debugViewName(static_cast<DebugView>(i)), selected) &&
                !selected) {
                *view = static_cast<DebugView>(i);
                changed = true;
            }
        }
        ImGui::EndCombo();
    }
    ImGui::End();
    return changed;
}

bool parseFogColor(const std::string &text, float out[3], std::string *error) {
    std::istringstream stream(text);
    float color[3];
    std::string extra;
    if (!(stream >> color[0] >> color[1] >> color[2]) || (stream >> extra)) {
        if (error != nullptr) {
            *error = "render.fog.color needs three numbers, e.g. \"0.8 0.85 1\"";
        }
        return false;
    }
    for (int i = 0; i < 3; ++i) {
        if (!(color[i] >= 0.0f && color[i] <= 1.0f)) {
            if (error != nullptr) {
                *error = "render.fog.color components must be between 0 and 1";
            }
            return false;
        }
    }
    std::copy(color, color + 3, out);
    return true;
}

bool parseDebugView(const std::string &text, DebugView *out, std::string *error) {
    for (int i = 0; i < static_cast<int>(DebugView::Count_); ++i) {
        if (text == debugViewName(static_cast<DebugView>(i))) {
            *out = static_cast<DebugView>(i);
            return true;
        }
    }
    if (error != nullptr) {
        std::string names;
        for (int i = 0; i < static_cast<int>(DebugView::Count_); ++i) {
            names += (i == 0 ? "" : ", ") + std::string(debugViewName(static_cast<DebugView>(i)));
        }
        *error = "unknown debug view '" + text + "' (" + names + ")";
    }
    return false;
}

bool parseEnvironment(const std::string &text, EnvironmentSettings *out, std::string *hdriPath,
                      std::string *error) {
    if (text.empty() || text == "off") {
        out->mode = EnvironmentMode::Off;
        return true;
    }
    if (text == "sky") {
        out->mode = EnvironmentMode::Sky;
        return true;
    }
    if (text.rfind("color", 0) == 0) {
        float color[3];
        std::string reason;
        if (!parseVec3(text.substr(5), color, &reason)) {
            if (error != nullptr) {
                *error = "color needs three numbers (\"color r g b\"): " + reason;
            }
            return false;
        }
        out->mode = EnvironmentMode::Color;
        std::copy(color, color + 3, out->color);
        return true;
    }
    if (text.size() > 4 && text.compare(text.size() - 4, 4, ".hdr") == 0) {
        out->mode = EnvironmentMode::Hdri;
        if (hdriPath != nullptr) {
            *hdriPath = text;
        }
        return true;
    }
    if (error != nullptr) {
        *error = "unknown environment '" + text +
                 "' (off, sky, \"color r g b\" or the virtual path of a .hdr file)";
    }
    return false;
}

bool parseTonemap(const std::string &text, Tonemap *out, std::string *error) {
    static const std::pair<const char *, Tonemap> NAMES[] = {{"none", Tonemap::None},
                                                             {"reinhard", Tonemap::Reinhard},
                                                             {"aces", Tonemap::Aces},
                                                             {"neutral", Tonemap::Neutral}};
    for (const auto &[name, value] : NAMES) {
        if (text == name) {
            *out = value;
            return true;
        }
    }
    if (error != nullptr) {
        *error = "unknown tonemapper '" + text + "' (none, reinhard, aces or neutral)";
    }
    return false;
}

bool parseVec3(const std::string &text, float out[3], std::string *error) {
    std::istringstream stream(text);
    float values[3];
    std::string token;
    int count = 0;
    while (stream >> token) {
        char *end = nullptr;
        const float value = std::strtof(token.c_str(), &end);
        if (count == 3 || end == token.c_str() || *end != '\0' || !std::isfinite(value)) {
            if (error != nullptr) {
                *error = count == 3 ? "has more than 3 numbers"
                                    : "'" + token + "' is not a finite number";
            }
            return false;
        }
        values[count++] = value;
    }
    if (count != 3) {
        if (error != nullptr) {
            *error = "needs 3 numbers: x y z";
        }
        return false;
    }
    std::copy(values, values + 3, out);
    return true;
}

bool parseClearColor(const std::string &text, float out[4], std::string *error) {
    std::istringstream stream(text);
    float values[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    int count = 0;
    std::string token;
    while (stream >> token) {
        if (count == 4) {
            if (error != nullptr) {
                *error = "has more than 4 numbers";
            }
            return false;
        }
        char *end = nullptr;
        const float value = std::strtof(token.c_str(), &end);
        if (end == token.c_str() || *end != '\0' || !(value >= 0.0f && value <= 1.0f)) {
            if (error != nullptr) {
                *error = "'" + token + "' is not a number between 0 and 1";
            }
            return false;
        }
        values[count++] = value;
    }
    if (count < 3) {
        if (error != nullptr) {
            *error = "needs 3 or 4 numbers: r g b [a]";
        }
        return false;
    }
    std::copy(values, values + 4, out);
    return true;
}

void registerRenderCVars(CVarRegistry &registry) {
    if (registry.exists("render.width")) {
        return;
    }
    auto size = [&](const char *name, int64_t defaultValue, const char *description) {
        registry.add<int64_t>(
            name, defaultValue, description, CVAR_NONE, [](const CVarValue &value) -> std::string {
                const int64_t v = std::get<int64_t>(value);
                return (v >= 1 && v <= 16384)
                           ? std::string()
                           : "must be between 1 and 16384, got " + std::to_string(v);
            });
    };
    size("render.width", 1280,
         "Width of the offscreen render target in pixels (read when the renderer is created)");
    size("render.height", 720,
         "Height of the offscreen render target in pixels (read when the renderer is created)");
    registry.add<std::string>(
        "render.quality", "high",
        "Quality preset: low, medium, high or ultra; fills the Preset cvar layer, every config "
        "file and --set still win (Task 11.0; applied when the player starts)",
        CVAR_SAVED, [](const CVarValue &value) -> std::string {
            QualityLevel level;
            std::string error;
            return parseQualityLevel(std::get<std::string>(value), &level, &error) ? std::string()
                                                                                   : error;
        });
    registry.add<bool>("render.test_triangle", false,
                       "Draw the hard-coded test triangle (Task 2.6; read when the player starts)");
    registry.add<int64_t>(
        "render.max_anisotropy", 16,
        "Upper limit of the anisotropic sampler (1 = off; read when the renderer is created)",
        CVAR_NONE, [](const CVarValue &value) -> std::string {
            const int64_t v = std::get<int64_t>(value);
            return (v >= 1 && v <= 16) ? std::string()
                                       : "must be between 1 and 16, got " + std::to_string(v);
        });
    registry.add<bool>("render.ui", false,
                       "Draw the Dear ImGui overlay on top of every frame (Task 2.12b; read when "
                       "the player starts)");
    registry.add<bool>("perf.overlay", false,
                       "Draw the performance overlay (CPU/GPU frame graph and GPU pass table, Task "
                       "10.0; read when the player starts)");
    registry.add<bool>("perf.overlay_freeze", false,
                       "Show fixed synthetic numbers in the performance overlay instead of the "
                       "live ones (golden image, Task 10.0)");
    registry.add<bool>(
        "render.ui_test_window", false,
        "Show the fixed ImGui test window in the overlay (Task 2.12b; needs render.ui)");
    registry.add<bool>("render.test_cube", false,
                       "Draw the test cube (Task 2.7; read when the player starts)");
    registry.add<std::string>(
        "render.test_scene", "",
        "Draw a named test scene instead: overlap_a, overlap_b, convention, ... spheres, "
        "transparent (Task 2.8, 5.2; read when the player starts)",
        CVAR_NONE, [](const CVarValue &value) -> std::string {
            const std::string &name = std::get<std::string>(value);
            const auto &names = testSceneNames();
            return (name.empty() || std::find(names.begin(), names.end(), name) != names.end())
                       ? std::string()
                       : "unknown test scene '" + name + "'";
        });
    auto vec3 = [&](const char *name, const char *defaultValue, const char *description) {
        registry.add<std::string>(
            name, defaultValue, description, CVAR_NONE, [](const CVarValue &value) -> std::string {
                float ignored[3];
                std::string reason;
                return parseVec3(std::get<std::string>(value), ignored, &reason) ? std::string()
                                                                                 : reason;
            });
    };
    vec3("render.camera_position", "0 1 4",
         "Camera position \"x y z\" in metres for the debug model view (Task 3.3b; read when the "
         "player starts)");
    vec3("render.camera_target", "0 0 0",
         "Point the camera looks at \"x y z\" for the debug model view (Task 3.3b; read when the "
         "player starts)");
    registry.add<double>("render.exposure", 1.0,
                         "Linear multiplier on the lit colour (Task 5.2; replaced by the exposure "
                         "of Task 5.8; read when the player starts)",
                         CVAR_NONE, [](const CVarValue &value) -> std::string {
                             const double v = std::get<double>(value);
                             return (v >= 0.0 && v <= 1e6) ? std::string()
                                                           : "must be between 0 and 1000000";
                         });
    registry.add<std::string>(
        "render.environment", "off",
        "Light from all around (Task 5.7): off (the constant render.ambient), sky (procedural), "
        "\"color r g b\" or the virtual path of an equirectangular "
        ".hdr file; read when the player starts",
        CVAR_NONE, [](const CVarValue &value) -> std::string {
            EnvironmentSettings ignored;
            std::string reason;
            return parseEnvironment(std::get<std::string>(value), &ignored, nullptr, &reason)
                       ? std::string()
                       : reason;
        });
    vec3("render.environment.sun", "0.4 0.8 0.3",
         "Direction towards the sun of the procedural sky \"x y z\" (Task 5.7; read when the "
         "player starts)");
    registry.add<double>("render.environment.intensity", 1.0,
                         "Multiplier on the environment light and its background (Task 5.7; read "
                         "when the player starts)",
                         CVAR_NONE, [](const CVarValue &value) -> std::string {
                             const double v = std::get<double>(value);
                             return (v >= 0.0 && v <= 1e6) ? std::string()
                                                           : "must be between 0 and 1000000";
                         });
    registry.add<bool>("render.environment.background", true,
                       "Draw the environment behind the meshes of the lit view (Task 5.7; read "
                       "when the player starts)");
    // Task 5.8, the post chain (decision 037)
    registry.add<bool>("render.post", true,
                       "Exposure, bloom and the tonemapper on lit views (Task 5.8; unlit views and "
                       "debug views are never tonemapped; read when the player starts)");
    registry.add<std::string>(
        "render.tonemap", "neutral",
        "Tonemapper: none (clamp), reinhard, aces or neutral (Khronos PBR Neutral) (Task 5.8; read "
        "when the player starts)",
        CVAR_NONE, [](const CVarValue &value) -> std::string {
            Tonemap ignored;
            std::string reason;
            return parseTonemap(std::get<std::string>(value), &ignored, &reason) ? std::string()
                                                                                 : reason;
        });
    registry.add<double>("render.exposure.ev", 0.0,
                         "Exposure compensation in stops (Task 5.8; with the auto exposure it is "
                         "added to it; read when the player starts)",
                         CVAR_NONE, [](const CVarValue &value) -> std::string {
                             const double v = std::get<double>(value);
                             return (v >= -16.0 && v <= 16.0) ? std::string()
                                                              : "must be between -16 and 16";
                         });
    registry.add<bool>("render.exposure.auto", false,
                       "Auto exposure from a luminance histogram of the scene (Task 5.8; read when "
                       "the player starts)");
    registry.add<double>(
        "render.exposure.speed", 2.0,
        "How fast the auto exposure adapts, 1/seconds (Task 5.8; read when the player starts)",
        CVAR_NONE, [](const CVarValue &value) -> std::string {
            const double v = std::get<double>(value);
            return (v >= 0.0 && v <= 100.0) ? std::string() : "must be between 0 and 100";
        });
    registry.add<double>("render.bloom.strength", 0.04,
                         "Fraction of the blurred picture mixed into the picture, 0 = no bloom "
                         "(Task 5.8; read when the player starts)",
                         CVAR_NONE, [](const CVarValue &value) -> std::string {
                             const double v = std::get<double>(value);
                             return (v >= 0.0 && v <= 1.0) ? std::string()
                                                           : "must be between 0 and 1";
                         });
    // Task 13.2a (decision 125): color grading, read every frame by the player
    registry.add<bool>("render.grading.enabled", false,
                       "Color grading after the tonemapper (Task 13.2a); off = the picture is identical to the ungraded one");
    {
        auto range = [&](const char *name, double value, double lo, double hi, const char *description) {
            registry.add<double>(name, value, description, CVAR_NONE, [lo, hi](const CVarValue &v) -> std::string {
                const double x = std::get<double>(v);
                return (x >= lo && x <= hi) ? std::string() : "must be between " + std::to_string(lo) + " and " + std::to_string(hi);
            });
        };
        range("render.grading.temperature", 0.0, -1.0, 1.0, "White balance, -1 cooler .. 1 warmer (Task 13.2a)");
        range("render.grading.tint", 0.0, -1.0, 1.0, "White balance tint, -1 green .. 1 magenta (Task 13.2a)");
        range("render.grading.contrast", 1.0, 0.1, 3.0, "Contrast around middle gray (Task 13.2a)");
        range("render.grading.saturation", 1.0, 0.0, 3.0, "Saturation, 0 = black and white (Task 13.2a)");
        range("render.grading.lut_strength", 1.0, 0.0, 1.0, "How much of the 3D LUT is applied (Task 13.2a)");
    }
    registry.add<std::string>("render.grading.lut", "",
                              "Virtual path of a .cube 3D LUT, e.g. project://grading/warm.cube; empty = none (Task 13.2a)");
    vec3("render.grading.lift", "0 0 0", "Added to the shadows \"r g b\" (Task 13.2a)");
    vec3("render.grading.gamma", "1 1 1", "Midtones \"r g b\", above 1 brightens (Task 13.2a)");
    vec3("render.grading.gain", "1 1 1", "Multiplies the highlights \"r g b\" (Task 13.2a)");
    vec3("render.ambient", "0.2 0.2 0.25",
         "Constant ambient radiance \"r g b\" of the lit view, linear (Task 5.2; read when the "
         "player starts)");
    registry.add<bool>("render.depth_prepass", true,
                       "Draw opaque meshes depth-only first, then shade each pixel once (Task 5.3; "
                       "the image is identical; read when the player starts)");
    registry.add<bool>(
        "render.gpu_cull", true,
        "Cull the opaque and masked static draws on the GPU and draw them from indirect lists "
        "(Task 10.3b; off: the CPU path, the image is identical; read when the player starts)");
    registry.add<bool>(
        "render.meshlets", false,
        "Draw the culled instances through task and mesh shaders that test every meshlet (Task "
        "10.6; needs VK_EXT_mesh_shader and the depth pre-pass, off: the indexed indirect draws, "
        "the image is identical; read when the player starts)");
    registry.add<bool>("render.occlusion", true,
                       "Hi-Z occlusion culling on top of the GPU culling: the instances hidden "
                       "behind what was drawn are skipped (Task 10.4; off: the frustum test alone, "
                       "the image is identical; read when the player starts)");
    registry.add<double>("render.lod_bias", 0.0,
                         "Level of detail bias: a draw may use a coarser level while its "
                         "screen-space error stays within one pixel times 2^bias (+1 = twice the "
                         "error; Task 10.5; read when the player starts)");
    registry.add<int64_t>(
        "render.lod_force", -1,
        "Level of detail: -1 = chosen by screen-space error, N = every draw with levels uses level "
        "N (0 = never coarser; Task 10.5; read when the player starts)");
    registry.add<bool>("render.cull", true,
                       "Skip colour-pass draws outside the camera frustum (Task 10.3; off: record "
                       "every draw, the image is identical; read when the player starts)");
    registry.add<bool>("render.motion_vectors", false,
                       "Write per-pixel motion vectors after the lit pass (Task 11.1; TAA needs "
                       "them; read when the player starts)");
    registry.add<bool>(
        "render.taa", true,
        "Temporal anti-aliasing: blend each jittered frame into a motion-compensated history (Task "
        "11.2; turns on the motion vectors and the jitter; read when the player starts)");
    registry.add<double>("render.taa.weight", 0.1,
                         "The new frame's share of a TAA pixel, 0.01..1: smaller = smoother and "
                         "slower to react (Task 11.2; read when the player starts)",
                         CVAR_NONE, [](const CVarValue &value) -> std::string {
                             const double v = std::get<double>(value);
                             return (v >= 0.01 && v <= 1.0) ? std::string()
                                                            : "must be between 0.01 and 1";
                         });
    registry.add<bool>("render.jitter", false,
                       "Move the projection by a sub-pixel Halton(2, 3) offset every frame (Task "
                       "11.1; for TAA; read when the player starts)");
    registry.add<bool>("render.reflection_probes", true,
                       "Box reflection probes: baked from the scene at load and reflected "
                       "parallax-corrected by the lit shader (Task 11.8a, decision 100)");
    registry.add<bool>(
        "render.lightmaps", true,
        "Baked lightmaps: the lit shader takes the indirect diffuse light of static draws that "
        "have a lightmap from it instead of the environment (Task 11.9c, decision 105)");
    registry.add<bool>(
        "render.ssr", false,
        "Screen-space reflections: the lit shader ray marches a depth pyramid and reflects the "
        "previous frame's colour, the probes and the environment fill in where the ray misses; "
        "needs the depth pre-pass and environment lighting (Task 11.8b, decision 102)");
    registry.add<int64_t>("render.ssr.max_steps", 48,
                          "SSR: most steps of one ray through the depth pyramid, 4..256", CVAR_NONE,
                          [](const CVarValue &value) -> std::string {
                              const int64_t v = std::get<int64_t>(value);
                              return (v >= 4 && v <= 256)
                                         ? std::string()
                                         : "must be between 4 and 256, got " + std::to_string(v);
                          });
    registry.add<bool>("render.decals", true,
                       "Box-projected decals applied in the lit shader (base colour, normal, "
                       "roughness; Task 11.5, decision 096)");
    registry.add<int64_t>("render.decals.max", 256,
                          "Most decals shaded per frame and the size of the gameplay decal pool "
                          "(oldest are reused first; 1..1024)");
    registry.add<bool>("render.particles", true,
                       "GPU particles: emitters are simulated in compute passes and drawn as soft "
                       "billboards after the opaque scene (Task 11.6, decision 097)");
    registry.add<int64_t>("render.particles.max", 16384,
                          "Size of the GPU particle pool, 64..131072 (spawns past it are dropped "
                          "and counted; read when the player starts)",
                          CVAR_NONE, [](const CVarValue &value) -> std::string {
                              const int64_t v = std::get<int64_t>(value);
                              return (v >= 64 && v <= 131072)
                                         ? std::string()
                                         : "must be between 64 and 131072, got " +
                                               std::to_string(v);
                          });
    registry.add<bool>("render.gtao", true,
                       "Ground-truth ambient occlusion from the depth (half resolution, denoised) "
                       "on the ambient and image-based light of the lit shader; needs the depth "
                       "pre-pass and a perspective camera (Task 11.7, decision 098)");
    registry.add<bool>(
        "render.fog", false,
        "Volumetric fog: a 160x90x64 froxel volume of height fog and FogVolume boxes, lit by the "
        "sun (cascaded shadow maps), the clustered lights and the ambient light, applied in the "
        "lit shader, the Blend materials and the sky (Task 11.10, decision 106)");
    registry.add<std::string>("render.fog.color", "1 1 1",
                              "Fog: albedo of the global fog, three numbers 0..1 (Task 11.10)",
                              CVAR_NONE, [](const CVarValue &value) -> std::string {
                                  float color[3];
                                  std::string reason;
                                  return parseFogColor(std::get<std::string>(value), color, &reason)
                                             ? std::string()
                                             : reason;
                              });
    registry.add<bool>("render.clustered", true,
                       "Clustered lights: the lit shader loops over the lights of its fragment's "
                       "16x9x24 cluster instead of over all of them, and up to 1024 lights are "
                       "shaded instead of 256 (Task 11.4, decision 095)");
    registry.add<bool>("render.gpu_scene", true,
                       "Keep the instances in a persistent GPU table and upload only the records "
                       "that changed (Task 10.2; off: rebuild it every frame, the image is "
                       "identical; read when the player starts)");
    // Task 5.5, cascaded shadow maps (decision 034)
    auto ranged = [&](const char *name, double defaultValue, double low, double high,
                      const char *description) {
        registry.add<double>(name, defaultValue, description, CVAR_NONE,
                             [low, high, name](const CVarValue &value) -> std::string {
                                 const double v = std::get<double>(value);
                                 return (v >= low && v <= high)
                                            ? std::string()
                                            : std::format("{} must be between {} and {}, got {}",
                                                          name, low, high, v);
                             });
    };
    ranged(
        "render.ssr.thickness", 0.5, 0.01, 10.0,
        "SSR: how far, in metres, a ray may pass behind a surface and still hit it (Task 11.8b)");
    ranged("render.ssr.intensity", 1.0, 0.0, 4.0, "SSR: scales the traced reflection (Task 11.8b)");
    ranged("render.fog.density", 0.02, 0.0, 10.0,
           "Fog: extinction per metre of the global fog at and below render.fog.height (0 = only "
           "the FogVolume boxes; Task 11.10)");
    ranged("render.fog.height", 0.0, -1000.0, 1000.0,
           "Fog: world height in metres (y) below which the global fog has its full density (Task "
           "11.10)");
    ranged("render.fog.height_falloff", 0.2, 0.0, 10.0,
           "Fog: how fast the global fog thins out per metre above render.fog.height (0 = uniform; "
           "Task 11.10)");
    ranged("render.fog.anisotropy", 0.3, -0.95, 0.95,
           "Fog: Henyey-Greenstein g, above 0 scatters towards the direction the light travels "
           "(Task 11.10)");
    ranged("render.fog.max_distance", 100.0, 1.0, 500.0,
           "Fog: metres from the camera where the volume ends; the fog keeps its value behind it "
           "(Task 11.10)");
    // Task 13.2b (decision 129): depth of field and motion blur. Off by default: a look, not a fix
    registry.add<bool>("render.dof", false,
                       "Depth of field: blur by the camera's focus distance, focal length and "
                       "aperture, half-resolution gather before TAA (Task 13.2b, decision 129)");
    registry.add<int64_t>("render.dof.samples", 16,
                          "Depth of field: gather taps per half-resolution pixel, 8..64", CVAR_NONE,
                          [](const CVarValue &value) -> std::string {
                              const int64_t v = std::get<int64_t>(value);
                              return (v >= 8 && v <= 64)
                                         ? std::string()
                                         : "must be between 8 and 64, got " + std::to_string(v);
                          });
    ranged("render.dof.max_radius", 12.0, 1.0, 32.0,
           "Depth of field: the largest blur radius in pixels (Task 13.2b)");
    registry.add<bool>("render.motion_blur", false,
                       "Motion blur along the motion vectors, tile max velocity; turns the motion "
                       "vectors on; the view model is excluded (Task 13.2b, decision 129)");
    registry.add<int64_t>("render.motion_blur.samples", 12,
                          "Motion blur: taps along the velocity, 4..64", CVAR_NONE,
                          [](const CVarValue &value) -> std::string {
                              const int64_t v = std::get<int64_t>(value);
                              return (v >= 4 && v <= 64)
                                         ? std::string()
                                         : "must be between 4 and 64, got " + std::to_string(v);
                          });
    ranged("render.motion_blur.shutter", 0.5, 0.0, 2.0,
           "Motion blur: share of the frame the shutter is open (scales the velocity; Task 13.2b)");
    ranged("render.motion_blur.max", 32.0, 1.0, 128.0,
           "Motion blur: the longest blur in pixels (Task 13.2b)");
    ranged("render.gtao.radius", 1.0, 0.05, 5.0,
           "GTAO: how far from a pixel, in metres, occluders count (Task 11.7)");
    ranged("render.gtao.intensity", 2.0, 0.1, 4.0,
           "GTAO: exponent of the occlusion, above 1 = darker creases (Task 11.7)");
    ranged("render.scale", 1.0, 0.5, 1.0,
           "Render scale: the scene renders at this share of the output size and TAA (or FSR 1 "
           "EASU without TAA) upscales it; the UI stays at full size (Task 11.3, decision 094; "
           "read when the player starts)");
    ranged("render.sharpness", -1.0, -1.0, 1.0,
           "FSR 1 RCAS sharpening after the tonemap: -1 = automatic (0.9 when render.scale < 1, "
           "else off), 0 = off, up to 1 = strongest (Task 11.3; read when the player starts)");
    registry.add<bool>("render.shadow", true,
                       "Cascaded shadow maps for the first directional light that casts shadows "
                       "(Task 5.5; read when the player starts)");
    registry.add<int64_t>("render.shadow.size", 2048,
                          "Texels per side of one shadow cascade, 256..8192 (Task 5.5; read when "
                          "the renderer is created)",
                          CVAR_NONE, [](const CVarValue &value) -> std::string {
                              const int64_t v = std::get<int64_t>(value);
                              return (v >= 256 && v <= 8192)
                                         ? std::string()
                                         : "must be between 256 and 8192, got " + std::to_string(v);
                          });
    ranged("render.shadow.distance", 120.0, 1.0, 5000.0,
           "Metres from the camera where the shadows end (Task 5.5; read when the player starts)");
    ranged("render.shadow.lambda", 0.85, 0.0, 1.0,
           "Cascade split spacing: 0 = equal slices, 1 = logarithmic (Task 5.5; read when the "
           "player starts)");
    ranged("render.shadow.normal_bias", 1.5, 0.0, 20.0,
           "Shadow texels the lit position is moved along the normal (Task 5.5; read when the "
           "player starts)");
    ranged("render.shadow.depth_bias", 0.01, 0.0, 10.0,
           "Metres the stored shadow depth is pulled towards the light (Task 5.5; read when the "
           "player starts)");
    registry.add<int64_t>("render.shadow.pcf", 1,
                          "Shadow filter radius in taps, 0..3: each tap is a 2x2 hardware "
                          "comparison (Task 5.5; read when the player starts)",
                          CVAR_NONE, [](const CVarValue &value) -> std::string {
                              const int64_t v = std::get<int64_t>(value);
                              return (v >= 0 && v <= 3)
                                         ? std::string()
                                         : "must be between 0 and 3, got " + std::to_string(v);
                          });
    registry.add<int64_t>("render.shadow.atlas_size", 2048,
                          "Texels per side of the spot and point light shadow atlas, 256..8192 "
                          "(Task 5.6; read when the renderer is created)",
                          CVAR_NONE, [](const CVarValue &value) -> std::string {
                              const int64_t v = std::get<int64_t>(value);
                              return (v >= 256 && v <= 8192)
                                         ? std::string()
                                         : "must be between 256 and 8192, got " + std::to_string(v);
                          });
    registry.add<int64_t>("render.shadow.atlas_tile", 512,
                          "Texels per side of one atlas tile, 64..8192, the atlas size a multiple "
                          "of it (Task 5.6; read when the renderer is created)",
                          CVAR_NONE, [](const CVarValue &value) -> std::string {
                              const int64_t v = std::get<int64_t>(value);
                              return (v >= 64 && v <= 8192)
                                         ? std::string()
                                         : "must be between 64 and 8192, got " + std::to_string(v);
                          });
    registry.add<int64_t>("render.shadow.atlas_budget", 16,
                          "Most atlas tiles used per frame, 0..32; a spot light takes 1, a point "
                          "light 6 (Task 5.6; read when the player starts)",
                          CVAR_NONE, [](const CVarValue &value) -> std::string {
                              const int64_t v = std::get<int64_t>(value);
                              return (v >= 0 && v <= 32)
                                         ? std::string()
                                         : "must be between 0 and 32, got " + std::to_string(v);
                          });
    registry.add<bool>("render.shadow.atlas_view", false,
                       "Draw the shadow atlas as an inset in the bottom left corner (Task 5.6; "
                       "read when the player starts)");
    registry.add<bool>("render.shadow.stabilize", true,
                       "Snap the cascades to the shadow texel grid so edges do not shimmer when "
                       "the camera moves (Task 5.5; read when the player starts)");
    registry.add<bool>("render.overdraw", false,
                       "Count the lit fragment invocations on the GPU into "
                       "render.overdraw.fragments (Task 5.3; read when the player starts)");
    registry.add<std::string>(
        "render.debug_view", "none",
        "What meshes show: none (lit), normals, base_color, roughness, metallic, ao, emissive, "
        "cascades, shadow_atlas, overdraw, light_count, wireframe, "
        "lighting_only, ibl_only, depth, entity_id, velocity, taa_rejection, render_scale, "
        "clusters, decals, particles, gtao, reflections, ssr, lightmap or fog (Task 3.3b, 5.1, "
        "5.2, 5.10, 11.4, 11.6, 11.7, 11.10; read when the player starts)",
        CVAR_NONE, [](const CVarValue &value) -> std::string {
            DebugView ignored;
            std::string reason;
            return parseDebugView(std::get<std::string>(value), &ignored, &reason) ? std::string()
                                                                                   : reason;
        });
    registry.add<bool>("render.model_materials", true,
                       "Draw the debug model with its cooked materials (colour, texture, alpha "
                       "mask, double-sided) instead of the debug palette (Task 3.5)");
    registry.add<std::string>("render.debug_model", "",
                              "GUID of a cooked model to load synchronously and draw (Task 3.3b; "
                              "read when the player starts)",
                              CVAR_NONE, [](const CVarValue &value) -> std::string {
                                  const std::string &text = std::get<std::string>(value);
                                  return (text.empty() || text.size() == 32)
                                             ? std::string()
                                             : "a GUID is 32 hex digits";
                              });
    registry.add<std::string>("render.debug_texture", "",
                              "GUID of a cooked texture to load and draw over the whole target "
                              "(Task 3.7; read when the player starts)",
                              CVAR_NONE, [](const CVarValue &value) -> std::string {
                                  const std::string &text = std::get<std::string>(value);
                                  return (text.empty() || text.size() == 32)
                                             ? std::string()
                                             : "a GUID is 32 hex digits";
                              });
    registry.add<std::string>(
        "render.clear_color", "0.02 0.02 0.04 1",
        "Colour the target is cleared to: linear \"r g b\" or \"r g b a\", each 0..1 (read when "
        "the player creates the renderer)",
        CVAR_NONE, [](const CVarValue &value) -> std::string {
            float ignored[4];
            std::string reason;
            return parseClearColor(std::get<std::string>(value), ignored, &reason) ? std::string()
                                                                                   : reason;
        });
}

} // namespace stok
