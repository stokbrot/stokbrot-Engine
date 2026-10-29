#pragma once

#include "stok/core/debug_draw.hpp"
#include "stok/core/export.hpp"
#include "stok/core/handle.hpp"
#include "stok/core/image.hpp"
#include "stok/gpu/gpu_device.hpp"
#include "stok/render/color_grading.hpp"
#include "stok/render/hdr_image.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

// The renderer facade: what the player, the editor and tests talk to. It owns the frame (GpuDevice
// begin/end), the offscreen colour target and the screenshot readback; no Vulkan type is visible
// here. Everything it draws goes into an offscreen image, which works without a window or swapchain
// (presentation is Task 2.5).
//
//   auto renderer = Renderer::create(device, {.width = 1280, .height = 720}, &error);
//   renderer->renderFrame({.clearColor = {0.1f, 0.2f, 0.4f, 1.0f}}, /*captureForReadback=*/true);
//   ImageRgba8 picture;
//   renderer->readLastCapture(&picture, &error);   // waits for the GPU
//   writePng("shot.png", picture, &error);

namespace stok {

class CVarRegistry;
class FrameStats;
class InputState;
class Vfs;
struct UiLayer;

struct RendererConfig {
    uint32_t width = 1280; // size of the offscreen target in pixels
    uint32_t height = 720;
    // Where shaders (engine://shaders/<name>.spv) are read from and the pipeline cache
    // (cache://pipeline_cache.bin) is loaded from and saved to. Without it the renderer can only
    // clear. Must outlive the renderer.
    Vfs *vfs = nullptr;
    // Upper limit of the Anisotropic sampler (Task 2.9); clamped to what the GPU supports. 1 turns
    // anisotropic filtering off.
    uint32_t maxAnisotropy = 16;
    // Task 2.12b: creates a Dear ImGui context (themed, stok/render/ui_theme.hpp) and draws
    // RenderView::ui on top of every frame, after the blit, in the 8-bit target. Needs vfs. The
    // ImGui context is the current one while RenderView::ui runs.
    bool ui = false;
    // Task 9.5: the game UI layer (stok/render/ui_layer.hpp): RenderView::uiLayer is drawn in the
    // pass `ui_rml` after the tonemapper. Needs vfs.
    bool uiLayer = false;
    // Task 5.5: texels per side of one cascade of the sun's shadow map (a 4-layer D32 array, 64 MiB
    // at 2048); 256..8192.
    uint32_t shadowMapSize = 2048;
    // Task 5.6: the atlas of spot and point light shadows, a D32 image of shadowAtlasSize^2 texels
    // cut into square tiles of shadowAtlasTile texels (a spot takes one tile, a point light six; 16
    // MiB at 2048). Size 256..8192, tile 64..size, the size a multiple of the tile.
    uint32_t shadowAtlasSize = 2048;
    uint32_t shadowAtlasTile = 512;
};

// A mesh for the renderer (Task 2.7, vertex format since Task 3.3b): the engine vertex of
// stok/asset/mesh_format.hpp (ModelVertex, the same 48 bytes; the render module cannot include
// asset, so the layout is repeated here and asserted equal where both are visible), pulled from a
// buffer by address (no vertex input state), 32-bit indices, triangle list. Counter-clockwise
// triangles (seen from outside, Y up) are front faces.
struct MeshVertex {
    float position[3];
    float normal[3];
    float uv[2]; // glTF convention, origin top left
    float tangent[4];
};
static_assert(sizeof(MeshVertex) == 48, "shaders/mesh.slang reads the vertices as 12 floats each");
// Task 7.8c (decision 055): the influence of up to four joints on a vertex. Weights sum to 1 (all 0
// = the vertex is not deformed).
struct MeshSkinVertex {
    uint16_t joints[4];
    float weights[4];
};
static_assert(sizeof(MeshSkinVertex) == 24,
              "shaders/skin.slang reads the skin stream as 6 words per vertex");
inline constexpr uint32_t MAX_SKIN_JOINTS = 256;
// Task 11.9c (decision 105): the second UV set of a static mesh (the cooked model's uv1, 0..1
// inside the model's lightmap rectangle).
struct MeshLightmapUv {
    float uv[2];
};
static_assert(sizeof(MeshLightmapUv) == 8, "the vertex stage reads the lightmap UVs as float2");
struct MeshData {
    std::vector<MeshVertex> vertices;
    std::vector<uint32_t> indices;
    // Task 11.9c: empty, or one per vertex. A separate GPU buffer (8 bytes per vertex), made only
    // when given, so a mesh without it costs nothing.
    std::vector<MeshLightmapUv> lightmapUvs;
    std::vector<MeshSkinVertex>
        skin; // empty (a static mesh) or one per vertex (a mesh that can be drawn with a palette)
};
struct MeshTag;
using MeshHandle = Handle<MeshTag>; // null/stale handles are harmless: destroyMesh returns false

// A texture for the renderer (Task 2.9): tightly packed RGBA8, row 0 at the top (or, Task 3.4a, a
// block-compressed mip chain). Colour data (albedo, emissive) is Rgba8Srgb (BC1/BC3/BC7 sRGB), data
// (normals, roughness, masks) is Rgba8Unorm (BC4/BC5 and the unorm variants) (CONVENTIONS). With
// generateMips the full chain down to 1x1 is built on the GPU.
struct TextureData {
    uint32_t width = 0;
    uint32_t height = 0;
    GpuFormat format = GpuFormat::Rgba8Srgb;
    std::vector<uint8_t> pixels;
    bool generateMips = true;
    // Task 3.4a: 0 = `pixels` are the texels of mip 0 and `generateMips` decides how many levels
    // there are. Above 0 = `pixels` is the whole precomputed chain of that many levels (level 0
    // first, each tightly packed: gpuImageChainBytes) and nothing is generated. Block-compressed
    // formats (BC1..BC7) need this; their width and height must be multiples of 4.
    uint32_t mipLevels = 0;
};
struct TextureTag;
using TextureHandle =
    Handle<TextureTag>; // null/stale handles are harmless: destroyTexture returns false

// Task 4.3a, owners Task 5.9: visibility of a draw (MeshDraw::flags). A view has an owner
// (RenderList::owner, 0 = none) and a draw has one (MeshDraw::owner, 0 = none); they match when
// both are the same non-zero number.
//  * ShadowOnly: skipped by the colour pass (still casts).
//  * OwnerOnly (first-person arms): drawn only by the view-model pass of the view whose owner it
//  is, and in no other view (it casts a shadow
//    only in that view too).
//  * HiddenFromOwner (the player's own body): skipped by the colour pass of the owner's view, drawn
//  by every other view; it still casts its
//    shadow into the owner's view.
enum DrawFlags : uint32_t {
    DRAW_OWNER_ONLY = 1u << 0,
    DRAW_HIDDEN_FROM_OWNER = 1u << 1,
    DRAW_SHADOW_ONLY = 1u << 2,
    DRAW_CASTS_SHADOW = 1u << 3,
};

// Task 5.1: the textures of a material, in the order of the GPU material (asset/material_asset.hpp
// has the same order).
enum class MaterialTextureSlot : uint32_t {
    BaseColor = 0,
    Normal,
    MetallicRoughness,
    Occlusion,
    Emissive,
    Count_
};
inline constexpr size_t MATERIAL_TEXTURE_SLOTS = static_cast<size_t>(MaterialTextureSlot::Count_);

// The three kinds of surface the renderer tells apart. Blend (Task 5.2) is alpha blended after all
// opaque and masked draws, back to front, and does not write depth; in the unlit debug views
// (base_color, normals) it still draws like Opaque.
enum class MaterialAlphaMode : uint8_t { Opaque, Mask, Blend };

// A material for the renderer (Task 5.1): the factors and textures of the glTF metallic-roughness
// model. Created with Renderer::createMaterial, referenced by MeshDraw::material. Colours are
// linear. A null texture handle means "none": the renderer reads a 1x1 fallback instead (white, or
// a flat normal for the normal map), so the factor alone decides.
struct MaterialDesc {
    float baseColor[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    float emissive[3] = {0.0f, 0.0f, 0.0f}; // emissive factor (times the emissive texture)
    float metallic = 0.0f;
    float roughness = 0.5f;
    MaterialAlphaMode alphaMode = MaterialAlphaMode::Opaque;
    float alphaCutoff = 0.5f; // 0..1, Mask only; quantised to 1/255 on the GPU
    bool doubleSided = false; // both faces are drawn (the default culls back faces)
    // Colour textures (base colour, emissive) are Rgba8Srgb, data textures (normal,
    // metallic-roughness, occlusion) Rgba8Unorm (CONVENTIONS).
    TextureHandle textures[MATERIAL_TEXTURE_SLOTS];

    friend bool operator==(const MaterialDesc &, const MaterialDesc &) = default;
};
struct MaterialTag;
using MaterialHandle =
    Handle<MaterialTag>; // null/stale handles are harmless: destroyMaterial returns false

// One draw of (a range of) a mesh (Task 3.3b). A cooked model is one mesh with a draw per submesh
// and instance. What the surface looks like comes from `material` (Task 5.1); until the lighting of
// Task 5.2 the colour is baseColor * the base colour texture. Task 10.5: one coarser version of a
// draw's triangles (simplified by the cooker): another index range of the same mesh and vertex
// offset, and how far, in object space, it can move a surface from level 0 (the cooker's relative
// error times the submesh extent).
struct MeshLod {
    uint32_t firstIndex = 0;
    uint32_t indexCount = 0;
    float error = 0.0f;
};
inline constexpr uint32_t MESH_MAX_EXTRA_LODS = 3;

struct MeshDraw {
    MeshHandle mesh;
    float model[16] = {1, 0, 0, 0, 0, 1, 0, 0,
                       0, 0, 1, 0, 0, 0, 0, 1}; // column-major, object -> world
    MaterialHandle material; // null = the renderer's default material (white, opaque, single sided)
    uint32_t firstIndex = 0; // the range drawn: indexCount 0 = from firstIndex to the end
    uint32_t indexCount = 0;
    int32_t vertexOffset = 0; // added to every index (a submesh of a shared vertex array)
    // Task 10.5: coarser versions of firstIndex/indexCount (that range is level 0), finest first,
    // error growing. The colour pass (not the shadows) picks the one whose screen-space error is
    // within the view's budget (RenderView::lodBias, lodForce). Skinned and view-model draws stay
    // at level 0.
    uint32_t lodCount = 0; // used entries of `lods`
    MeshLod lods[MESH_MAX_EXTRA_LODS];
    // Test aid: multiplies the colour by one that depends on the face normal (+X red, -X cyan, +Y
    // green, -Y magenta, +Z blue, -Z yellow, from the object-space normal), so the flat-coloured
    // test cube needs no vertex colours.
    bool axisColors = false;
    // Task 4.3a: the object -> world matrix at the start of the current fixed tick (the extraction
    // fills it from the transform's `previous`); the renderer uploads it with the draw for the
    // motion vectors of Phase 11. Leave it as the identity when nothing moves (Task 11.1: the
    // renderer then uses `model`, so a draw that really moved from the identity transform counts as
    // still).
    float previousModel[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    uint32_t flags = DRAW_CASTS_SHADOW; // DrawFlags
    uint32_t owner = 0; // Task 5.9: who the OwnerOnly / HiddenFromOwner flags refer to
    // Task 11.9a: the lightmap of this instance (an index chosen by the baker, -1 = none) and where
    // the model's lightmap UVs (uv1 of the cooked model, 0..1) sit inside it: uv = uv1 * scale +
    // offset, as (scaleX, scaleY, offsetX, offsetY). Carried to the GPU instance record; the lit
    // shader reads both when RenderView::lightmaps is on (and the mesh has lightmap UVs,
    // MeshData::lightmapUvs).
    int32_t lightmap = -1;
    float lightmapScaleOffset[4] = {1, 1, 0, 0};
    uint32_t pickId = 0; // Task 6.5: what DebugView::EntityId draws this mesh as (24 bits; 0 =
                         // nothing, the colour of the background)
    // Task 7.8c: the skin matrices of this draw (model * inverse bind, column-major,
    // `skinJointCount` * 16 floats; at most MAX_SKIN_JOINTS). The mesh must have been created with
    // a skin stream. The renderer deforms the vertices on the GPU for this frame and draws (and
    // shadows) the result; `model` still places the deformed mesh. Draws of one mesh that point at
    // the same palette share one deformation. The memory has to stay valid until renderFrame
    // returns. Null = a static draw. Motion vectors of skinned draws only follow `previousModel`.
    const float *skinMatrices = nullptr;
    uint32_t skinJointCount = 0;
};

// How a texture is read. All of them repeat outside 0..1.
enum class SamplerKind {
    Nearest,      // nearest texel, nearest mip
    LinearNoMips, // bilinear on mip 0 only: what minification looks like without mipmaps (aliasing)
    Trilinear,    // bilinear, blended between mips
    Anisotropic,  // trilinear plus anisotropic filtering (RendererConfig::maxAnisotropy)
    LinearMipNearest, // bilinear, but the mip is picked, not blended: the mip transitions show
    Count_
};

// A unit quad in the XY plane (corners at +-0.5, facing +Z, texture row 0 at +Y) drawn with
// `texture`. uvScale repeats the texture.
struct QuadDraw {
    TextureHandle texture;
    SamplerKind sampler = SamplerKind::Trilinear;
    float model[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    float uvScale[2] = {1.0f, 1.0f};
};

// Task 3.3b: what the mesh pass shows. None (Task 5.2): the lit PBR image. Normals: the world-space
// normal as colour (n * 0.5 + 0.5). BaseColor (Task 5.1): the unlit base colour (factor times
// texture), what every mesh looked like before lighting (the old goldens). Task 5.10, the rest
// (render.debug_view names in brackets): Roughness, Metallic, Ao and Emissive show that material
// value as it is shaded (grey, grey, grey, colour); Cascades tints each pixel by its shadow cascade
// (red, green, blue, yellow; grey outside the shadow distance); ShadowAtlas is the lit picture with
// the shadow atlas as an inset in the bottom left corner; Overdraw draws every fragment of every
// draw (no depth pre-pass, no depth write) additively: the brighter, the more layers; LightCount is
// a heat map (blue 1 to red 8 lights reaching the pixel, dark grey none); Wireframe draws the
// triangle edges; LightingOnly shades a white, non-metal, unoccluded material without emission (the
// light and the shadows alone); IblOnly is the light from the environment alone; Depth is a grey
// ramp of the distance in front of the camera (white near). Velocity (Task 11.1) shows the motion
// vectors: grey where nothing moves, red and green grow by 1/16 per pixel of motion in x and y (the
// raw value in the scene target: (0.5 + pixels / 16, 0.5 + pixels / 16, 0.5)). TaaRejection
// (Task 11.2) shows what TAA did to each pixel: red = how much the history was clipped, blue =
// history rejected (off screen or reset), green = motion (1 = 8 pixels). All but None, Normals,
// BaseColor and Wireframe use the lit shader and the shadow passes, show the raw value (no
// exposure, no post chain, no sky) and keep every other lit view setting. RenderScale (Task 11.3)
// is a checkerboard of the internal pixels at the output size (it renders at
// RenderView::renderScale like a normal view). Clusters (Task 11.4) tints each pixel by the number
// of lights in its cluster (blue 1 to red 32, dark grey none); it turns the clustered lights on.
// Decals (Task 11.5) tints each pixel by the number of decals that touch it (blue 1 to red 4, dark
// grey none). Particles (Task 11.6) is the lit scene (raw) with every particle quad added in a flat
// orange: overdraw of the particles shows as a brighter spot (it runs the particle passes even with
// render.particles off). Gtao (Task 11.7) shows the screen-space occlusion that darkens the ambient
// light (white = open; it runs the GTAO pass even with render.gtao off). Reflections (Task 11.8a)
// shows the specular light the lit shader reads for each pixel's reflection vector (at its
// roughness): from the reflection probes where they apply, from the global environment elsewhere,
// the pixels outside every probe at a quarter of the brightness (it turns the probes on, and bakes
// them, even with render.reflection_probes off). Ssr (Task 11.8b) shows what the screen-space
// reflections do for each pixel: dark grey = not traced (rough surface, no history yet), dark red =
// the ray missed or left the screen (the probes and the environment show), else the light the ray
// found weighted by its confidence (it runs the SSR passes even with render.ssr off). Lightmap
// (Task 11.9c) shows the raw baked value V (E / pi) of every draw that has a lightmap, dark grey
// for the others (it turns the lightmaps on even with render.lightmaps off). Fog (Task 11.10) shows
// how much of each pixel the volumetric fog hides: white = all of it (transmittance 0), black =
// none (it runs the fog passes even with render.fog off).
enum class DebugView {
    None,
    Normals,
    BaseColor,
    Roughness,
    Metallic,
    Ao,
    Emissive,
    Cascades,
    ShadowAtlas,
    Overdraw,
    LightCount,
    Wireframe,
    LightingOnly,
    IblOnly,
    Depth,
    EntityId,
    Velocity,
    TaaRejection,
    RenderScale,
    Clusters,
    Decals,
    Particles,
    Gtao,
    Reflections,
    Ssr,
    Lightmap,
    Fog,
    Count_
};
// The render.debug_view names, in enum order: none, normals, base_color, roughness, metallic, ao,
// emissive, cascades, shadow_atlas, overdraw, light_count, wireframe, lighting_only, ibl_only,
// depth, entity_id, velocity, taa_rejection, render_scale, clusters, decals, particles, gtao,
// reflections, ssr, lightmap, fog
STOK_API const char *debugViewName(DebugView view);
// The overlay's debug view dropdown (Task 5.10): a small ImGui window with a combo box; call it
// from RenderView::ui. Returns true when the selection changed.
STOK_API bool drawDebugViewWindow(DebugView *view);

// Task 4.3a: the renderer's only picture of the scene. The extraction (runtime module, Task 4.3b)
// fills it from the world every frame; test scenes and the player's debug model fill it by hand.
// The renderer never sees entities or components.
struct RenderCamera {
    // Column-major, world -> Vulkan clip space (y down, reversed-Z depth 0..1:
    // stok/render/camera.hpp). The shader's matrix is viewProjection * model.
    // previousViewProjection is the one of the previous frame (motion vectors, Phase 5).
    float viewProjection[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    float previousViewProjection[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    float position[3] = {
        0, 0,
        0}; // Task 5.2: the camera in world space (the specular term needs the view direction)
    // Task 13.2b (decision 129): the lens, for the depth of field (metres; the sensor height follows from fovY and the focal length)
    float nearPlane = 0.1f;
    float farPlane = 100.0f;
    float fovY = 1.0471976f;
    float focusDistance = 10.0f;
    float focalLength = 0.05f;
    float aperture = 2.8f; // f-number
};

enum class LightType : uint8_t { Directional, Point, Spot };

// Task 5.2: shaded by the lit view (up to MAX_SHADED_LIGHTS per frame; the rest are counted in
// render.lights.dropped). Physical units: `intensity` is lux for a directional light (illuminance
// on a surface facing it) and candela for point and spot lights (the radiant intensity is intensity
// * color, falling off with the square of the distance). The lit colour is multiplied by
// RenderView::exposure.
struct RenderLight {
    LightType type = LightType::Point;
    float position[3] = {0, 0, 0};
    float direction[3] = {0, -1, 0}; // directional and spot: the way the light travels
    float color[3] = {1, 1, 1};      // linear
    float intensity = 1.0f;
    float range = 10.0f;            // point and spot: smooth cut-off distance in metres, 0 = none
    float innerConeDegrees = 20.0f; // spot: full intensity inside this half angle
    float outerConeDegrees = 30.0f; // spot: no light outside this half angle
    bool castsShadows = false;      // Task 5.5: only the first directional light that sets it is
                                    // shadowed (cascaded shadow maps)
};
inline constexpr uint32_t MAX_SHADED_LIGHTS = 256;
// Task 11.4: with RenderView::clustered the lit view shades up to this many lights per frame (the
// rest are counted in render.lights.dropped)
inline constexpr uint32_t MAX_CLUSTERED_LIGHTS = 1024;

// Task 5.9: the camera of the view-model pass (first-person arms): its own projection (field of
// view) and a depth range squeezed against the near plane, so the arms are never clipped by a wall
// in the world. Reversed-Z: the pass draws with the viewport depth range [1 - depthRange, 1] after
// the world, so every view-model fragment is nearer than everything the world drew farther than
// near / (1 - depthRange).
struct ViewModelCamera {
    float viewProjection[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    float previousViewProjection[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    float depthRange = 0.01f;
};

// Task 11.5 (decision 096): a box decal projected onto the lit surfaces it overlaps. The box is the
// unit cube [-0.5, 0.5]^3 moved by `model` (object -> world; the scale is the size in metres); the
// decal looks down its local -Z, the surface it lies on has its normal along +Z. The material (base
// colour texture with alpha, normal map, roughness from the metallic-roughness texture) comes from
// `material`, null = the renderer's built-in bullet hole. Lit views with a perspective camera only;
// unlit debug views and the view-model pass show none.
struct RenderDecal {
    float model[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    MaterialHandle material;
    float color[4] = {1.0f, 1.0f, 1.0f, 1.0f}; // linear tint (rgb) and opacity (a)
    float fadeAngle = 1.2f; // radians: the decal fades out as the surface turns away from its axis,
                            // gone at this angle
    float fadeDistance = 60.0f;  // metres from the camera: fades over the last 30 %, gone beyond
    float normalStrength = 1.0f; // how much of the material's normal map shows
};
inline constexpr uint32_t MAX_DECALS =
    1024; // decals shaded per frame at most (the newest; RenderView::decalLimit lowers it)
inline constexpr uint32_t MAX_DECALS_PER_CLUSTER = 16;

// Task 11.6 (decision 097): a GPU particle effect, the data of one project://particles/<name>.json.
// Particles spawn at an emitter in a cone around its local +Z axis (coneAngle is the half angle)
// inside a ball of `radius`, with a speed and a lifetime picked at random in their ranges, and fly
// with gravity and drag. Size and colour run from the first value (birth) to the second (death)
// linearly; the colour is linear HDR rgb and opacity. `additive` adds the colour (flames, sparks,
// flashes), otherwise it is alpha blended. softness is the distance (m) over which a particle fades
// out where it meets a surface (0 = a hard cut at the surface). stretch > 0 draws a streak along
// the velocity instead of a billboard, longer by `stretch` metres per m/s of speed. `rate`
// particles per second are emitted all the time, `burst` once when the emitter appears.
struct ParticleEffect {
    std::string name;
    bool additive = false;
    float rate = 0.0f;
    uint32_t burst = 0;
    float lifetime[2] = {
        1.0f,
        1.0f}; // seconds; equal values make the alive count exact (stats render.particles.expected)
    float speed[2] = {1.0f, 1.0f};
    float coneAngle = 0.5f;
    float radius = 0.0f;
    float size[2] = {0.1f, 0.1f}; // metres across
    float color0[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    float color1[4] = {1.0f, 1.0f, 1.0f, 0.0f};
    float gravity[3] = {0.0f, -9.81f, 0.0f};
    float drag = 0.0f;
    float softness = 0.2f;
    float spin = 0.0f; // rad/s, the sign is random per particle
    float stretch = 0.0f;
};
// An emitter in the world: `id` identifies it from frame to frame (an id that was not in the last
// frame's list is new and fires its burst; one that is gone stops), `effect` indexes
// Renderer::setParticleEffects, `model` places it (object -> world, column-major; the effect points
// along local +Z).
struct RenderParticleEmitter {
    uint32_t id = 0;
    uint32_t effect = 0;
    float model[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    float rateScale = 1.0f;
};
inline constexpr uint32_t MAX_PARTICLE_EFFECTS = 64;
inline constexpr uint32_t MAX_PARTICLE_EMITTERS = 256;

// Task 11.8a (decision 100): a box reflection probe. The renderer bakes the lit scene seen from
// `position` into a cube map (six faces of `resolution` pixels, prefiltered like the environment's
// specular map) and the lit shader reflects it, parallax-corrected by the axis-aligned box position
// +- extents, wherever a fragment lies inside the box: fully inside by more than `blendDistance`
// from the box's faces, faded out towards the faces, so the global environment shows through at the
// edge. Where boxes overlap the two with the highest `importance` (then the highest weight) are
// mixed. `id` identifies the probe from frame to frame (a new id is baked); the probe is baked
// again when `version`, `position` or `resolution` change, or on Renderer::requestProbeBake. The
// box is axis-aligned in world space (a rotation is ignored).
struct RenderReflectionProbe {
    uint32_t id = 0;
    uint32_t version = 0;
    float position[3] = {0, 0, 0};
    float extents[3] = {5, 5, 5}; // half size of the box in metres
    float blendDistance =
        1.0f; // metres inside the box over which the weight rises from 0 (at a face) to 1
    uint32_t resolution =
        128; // side of the baked faces, 32 .. 512 (the prefiltered map is always 128)
    int32_t importance = 0;
};
inline constexpr uint32_t MAX_REFLECTION_PROBES =
    8; // probes baked and shaded at once (the first ones of the list)

// Task 11.10 (decision 106): a box of fog. The box is the unit cube [-0.5, 0.5]^3 of `model` (the
// entity's transform with its size as the scale), the fog inside adds `density` (extinction per
// metre) to the global fog and tints it with `color`; it fades out over `blendDistance` metres
// inside the faces.
struct RenderFogVolume {
    float model[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}; // column-major
    float color[3] = {1, 1, 1};
    float density = 0.1f;
    float blendDistance = 1.0f;
};
inline constexpr uint32_t MAX_FOG_VOLUMES =
    32; // volumes shaded at once (the first ones of the list)

// Task 13.2a (decision 125): a box of color grading, same box as RenderFogVolume. The camera inside blends `grading` over the
// global grading (the volumes arrive sorted by priority).
struct RenderPostVolume {
    float model[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}; // column-major
    float blendDistance = 1.0f;
    ColorGrading grading;
};
inline constexpr uint32_t MAX_POST_VOLUMES = 16;

struct RenderList {
    RenderCamera camera;
    uint32_t owner = 0; // Task 5.9: the owner of this view (see DrawFlags); 0 = none, then no draw
                        // is owner-only or hidden from it
    ViewModelCamera viewModel; // Task 5.9: used by the draws that are OwnerOnly for `owner`
    // Task 5.2: constant ambient radiance (linear), times the diffuse colour and occlusion; the
    // image-based lighting of Task 5.7 replaces it.
    float ambient[3] = {0, 0, 0};
    // Meshes drawn after the clear (and the triangle). Depth is tested against a D32 buffer cleared
    // to 0 with GREATER, so the order of the draws does not matter (Task 2.8).
    std::span<const MeshDraw> draws;
    std::span<const RenderLight> lights;
    std::span<const RenderDecal> decals; // Task 11.5: oldest first; with more than
                                         // RenderView::decalLimit the newest are kept
    std::span<const RenderParticleEmitter>
        particles; // Task 11.6: at most MAX_PARTICLE_EMITTERS are read
    std::span<const RenderReflectionProbe>
        reflectionProbes; // Task 11.8a: at most MAX_REFLECTION_PROBES are read
    std::span<const RenderFogVolume> fogVolumes; // Task 11.10: at most MAX_FOG_VOLUMES are read
    std::span<const RenderPostVolume> postVolumes; // Task 13.2a: blended by the caller (the player), the renderer ignores them
};

// Task 5.5: the sun's cascaded shadow maps. The first directional light with
// RenderLight::castsShadows is shadowed; the casters are the draws with DRAW_CASTS_SHADOW or
// DRAW_SHADOW_ONLY and a material that is not Blend. The lit view only.
struct ShadowSettings {
    bool enabled = true;
    float distance = 120.0f; // the shadows end this far from the camera (along its view direction)
    float splitLambda = 0.85f;     // 0 = equal slices, 1 = logarithmic
    float normalBiasTexels = 1.5f; // the lit position is moved this many shadow texels along the
                                   // normal (scaled up at grazing angles)
    float depthBiasMeters = 0.01f; // the stored depth is pulled this far towards the light
    int pcfRadius = 1; // taps either side of the filter, each a 2x2 hardware comparison: 0 = 2x2, 1
                       // = 3x3 taps, ...
    bool stabilize =
        true; // snap the cascades to the texel grid (off: the edges shimmer when the camera moves)
    // Task 5.6: spot and point lights with castsShadows share the atlas, the ones that are biggest
    // on screen first; this many tiles at most (0 = no local shadows; at most 32 and the atlas's
    // own tile count). Lights that do not fit are lit without a shadow
    // (render.shadow.atlas_dropped). The normal and depth biases and the PCF radius above apply to
    // them too.
    int atlasBudget = 16;
    bool showAtlas =
        false; // draw the atlas as an inset in the bottom left corner of the picture (debug view)
};

// Task 5.7: the light that comes from all around (decision 036). Off: the constant
// RenderList::ambient of Task 5.2. Otherwise the lit shader takes its ambient light from
// precomputed maps: diffuse from the irradiance, specular from the prefiltered reflection and a
// BRDF lookup table (split sum), and the view behind the meshes shows the environment. The maps are
// recomputed on the GPU only when the settings below change (render.ibl.recomputes), never per
// frame.
enum class EnvironmentMode : uint8_t {
    Off,   // the constant ambient, no sky behind the meshes
    Sky,   // a procedural sky with a sun lobe towards sunDirection
    Color, // the same colour from every direction (the furnace test)
    Hdri,  // an equirectangular image (`hdri`): +Y up, the middle column looks along +X, columns
           // grow towards +Z
};
struct EnvironmentSettings {
    EnvironmentMode mode = EnvironmentMode::Off;
    float sunDirection[3] = {0.4f, 0.8f,
                             0.3f}; // Sky: the direction towards the sun (need not be normalised)
    float color[3] = {1.0f, 1.0f, 1.0f};  // Color: linear radiance
    std::shared_ptr<const HdrImage> hdri; // Hdri: kept alive by the renderer while it is in use; a
                                          // different object means a new image
    float intensity =
        1.0f; // multiplies the light from the environment and its background (no recompute)
    bool showBackground = true; // draw the environment behind the meshes (lit views only)
};

// The precomputed maps, for tests and tools. Cube maps come back as six faces one after the other
// (+X -X +Y -Y +Z -Z), each size x size RGBA floats (row 0 at the top of the face).
enum class EnvironmentMap { Environment, Irradiance, Specular, BrdfLut };

// Task 5.8: the post chain that turns the linear scene target into the 8-bit picture: exposure
// (manual EV, optionally the auto exposure of a luminance histogram on top of it), bloom,
// tonemapper. It runs only for a lit view with `enabled`; unlit views (debug views, quads, the test
// triangle) keep the plain clamp and sRGB encode.
enum class Tonemap { None, Reinhard, Aces, Neutral }; // None clamps to 0..1 (what the blit did)
struct PostSettings {
    bool enabled = false;
    Tonemap tonemap =
        Tonemap::Neutral;      // the Khronos PBR Neutral operator, what the glTF Sample Viewer uses
    float exposureEv = 0.0f;   // stops: the linear exposure is 2^EV (a compensation on top of the
                               // auto exposure when that is on)
    bool autoExposure = false; // the scene's geometric-mean luminance is brought to middle grey
                               // (0.18), adapting over time
    float adaptationSpeed = 2.0f; // 1/seconds
    float bloomStrength = 0.04f;  // 0 = no bloom; the picture is mixed towards the blurred picture
                                  // by this fraction (energy conserving)
    float deltaSeconds =
        0.0f; // time since the last frame, for the adaptation; 0 jumps straight to the target
    ColorGrading grading; // Task 13.2a: after the tonemapper; disabled = identical to the ungraded picture
};
// Task 13.2b (decision 129): depth of field and motion blur on the scene target, before TAA. Both only run for a lit view without a debug view. The lens
// (focus distance, focal length, aperture) is the camera's (RenderCamera); the motion blur needs the motion vectors (it turns them on).
struct CameraFxSettings {
    bool dof = false;
    uint32_t dofSamples = 16;  // gather taps per half-resolution pixel (8 .. 64)
    float dofMaxRadius = 12.0f; // the largest circle of confusion radius, pixels
    bool motionBlur = false;
    uint32_t motionBlurSamples = 12; // taps along the velocity (4 .. 64)
    float shutter = 0.5f;            // fraction of the frame the shutter is open: scales the velocity (0 .. 2)
    float motionBlurMax = 32.0f;     // the longest blur, pixels
};
// The post chain's own images, for tests and tools: the bloom level `mip` (RGBA floats) or the
// adapted exposure (one float).
enum class PostImage { Bloom, Exposure };

struct RenderView {
    // Linear RGBA. The target is sRGB, so the stored 8-bit values are the sRGB encoding of this
    // colour: (0.5, 0.5, 0.5) reads back as 188.
    float clearColor[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    // Task 2.6: the hard-coded triangle of shaders/triangle.slang (needs RendererConfig::vfs). Goes
    // away with the first scene pass.
    bool drawTestTriangle = false;
    // Task 4.3a: the camera, the mesh draws and the lights (formerly viewProjection and meshes).
    RenderList list;
    DebugView debugView = DebugView::None;
    // Task 6.5: draw into the target (and capture it) without taking a swapchain image or
    // presenting, whatever the window does: picking renders DebugView::EntityId this way, so the id
    // colours are never shown.
    bool offscreen = false;
    ShadowSettings shadow;           // Task 5.5
    EnvironmentSettings environment; // Task 5.7
    PostSettings post;               // Task 5.8
    CameraFxSettings fx;             // Task 13.2b
    // Task 5.2: linear multiplier on the lit colour (the sun is ~100000 lux, so a physical scene
    // needs a small one); manual EV and auto exposure replace it in Task 5.8. The unlit views
    // ignore it.
    float exposure = 1.0f;
    // Task 5.3: the lit view first draws the opaque and alpha-masked meshes depth-only (pass
    // `depth_prepass`), then shades only the visible fragment of each pixel (depth test EQUAL, no
    // depth write). The image is identical either way; with it off the lit pass draws as before.
    bool depthPrepass = true;
    // Task 10.2: the instance table of the mesh draws lives in the GPU buffer between frames and
    // only changed records are written (stats render.instances.*). Off: the table is rebuilt every
    // frame in draw order. The image is identical.
    bool gpuScene = true;
    // Task 10.3 (render.cull): colour-pass draws whose bounding box (the mesh's, placed by the
    // draw's matrix) is outside the camera frustum are not recorded (stats render.visible /
    // render.culled). Skinned and view-model draws are never culled, and neither are shadow casters
    // (a caster outside the view can shadow into it). Off: every draw is recorded. The image is
    // identical.
    bool cull = true;
    // Task 10.3b (render.gpu_cull): the culling above runs on the GPU for the opaque and masked
    // static draws of lit views (render.gpu_scene on): a compute pass tests every instance and
    // builds indirect draw lists, so the CPU neither tests nor records those draws (stats
    // render.gpuCull.*). Off: the CPU path of Task 10.3a. The image is identical.
    bool gpuCull = true;
    // Task 10.4 (render.occlusion): Hi-Z occlusion culling on top of the GPU culling (needs it and
    // the depth pre-pass). What was drawn last frame is drawn in a first pre-pass, a depth pyramid
    // is built from it, and everything else inside the frustum is tested against the pyramid before
    // a second pre-pass draws what survives (stats render.occlusion.*). Off: the frustum test
    // alone. The image is identical.
    bool occlusion = true;
    // Task 10.6 (render.meshlets): the indirect draws of the pre-pass and the lit pass go through
    // task and mesh shaders (VK_EXT_mesh_shader) that test every meshlet of a visible instance
    // (frustum and normal cone) before it is drawn. Off, or without the extension
    // (GpuDeviceInfo::meshShaders), or without the depth pre-pass: the indexed indirect draws. The
    // image is identical.
    bool meshlets =
        false; // off: measured slower than the indexed draws on the benchmark scenes (decision 086)
    // Task 11.1 (render.motion_vectors, decision 092): after the lit pass, write the motion of
    // every pixel since the last frame (RG16F, UV units) from the depth and
    // RenderCamera::previousViewProjection, and draw the opaque and masked draws that move
    // (MeshDraw::previousModel differs, skinned, view-model) over it (passes velocity,
    // velocity_objects; stats render.motion.*). Lit views only; the picture is unchanged.
    // DebugView::Velocity turns it on too.
    bool motionVectors = false;
    // Task 11.1 (render.jitter): move the projection of the camera and the view-model by a
    // sub-pixel offset (Halton(2, 3), 16 phases) every frame, for the temporal anti-aliasing. The
    // motion vectors leave the jitter out. Lit views only.
    bool jitter = false;
    // Task 11.2 (render.taa, decision 093): temporal anti-aliasing of lit views (pass `taa`, stats
    // render.taa.*): the motion vectors and the jitter are on with it, and every frame is blended
    // into a history that follows them (3x3 nearest motion, Catmull-Rom history, variance clipping
    // in YCoCg). The post chain reads the result; readLastHdrCapture returns it too. Needs the post
    // chain (RendererConfig::vfs). Debug views other than ShadowAtlas and TaaRejection turn it off.
    // taaCurrentWeight is the new frame's share of a converged pixel (render.taa.weight);
    // resetHistory starts a new history this frame (a camera cut or teleport: otherwise the old
    // picture smears into the new one for a few frames).
    bool taa = false;
    float taaCurrentWeight = 0.1f;
    bool resetHistory = false;
    // Task 11.3 (render.scale, render.sharpness, decision 094): the scene renders at renderScale
    // (0.5 .. 1) of the output size and TAA upscales it (without TAA, FSR 1 EASU does). RCAS then
    // sharpens the tonemapped picture: sharpness 0 = off, (0, 1] = strength (stops = 2 * (1 -
    // sharpness)), negative = automatic (0.9 when scaled, off at the full size). The UI stays at
    // full size. Needs the post chain; lit views and the debug views None, ShadowAtlas and
    // RenderScale only (the others render at the full size). The target is recreated when the
    // internal size changes.
    float renderScale = 1.0f;
    float sharpness = -1.0f;
    // Task 11.4 (render.clustered, decision 095): the lit shader loops over the lights of its
    // fragment's cluster (a 16 x 9 x 24 froxel grid in the camera's view, built by the compute pass
    // `light_clusters`; stats render.clusters.*) instead of over every light, and up to
    // MAX_CLUSTERED_LIGHTS lights are shaded instead of MAX_SHADED_LIGHTS. The picture is the same
    // up to rounding. Lit views with a perspective camera only; the debug view Clusters turns it
    // on.
    bool clustered = false;
    // Task 11.5 (render.decals, render.decals.max, decision 096): RenderList::decals are applied by
    // the lit shader (listed per cluster, the compute pass runs even without `clustered`; stats
    // render.decals.*). Lit views with a perspective camera only; the debug view Decals turns it
    // on.
    bool decals = false;
    uint32_t decalLimit = 256;
    // Task 11.6 (render.particles, render.particles.max, decision 097): RenderList::particles are
    // simulated and drawn on the GPU (passes particles_sim and particles, after the opaque scene;
    // stats render.particles.*). The pool holds particleCapacity particles (64 .. 131072) and is
    // made when the first emitter appears. The simulation advances by particleDeltaSeconds per
    // rendered frame. Lit views with a perspective camera only; the debug view Particles turns it
    // on.
    bool particles = false;
    // Task 11.7 (render.gtao, render.gtao.radius, render.gtao.intensity, decision 098):
    // ground-truth ambient occlusion from the pre-pass depth darkens the ambient and image-based
    // light of the lit shader (not the view model or blended materials). Lit views with a
    // perspective camera and the depth pre-pass only; the debug view Gtao turns it on. Off: the
    // picture is exactly the one without it.
    bool gtao = false;
    float gtaoRadius = 1.0f;    // metres
    float gtaoIntensity = 2.0f; // exponent of the occlusion
    // Task 11.8a (render.reflection_probes, decision 100): RenderList::reflectionProbes are baked
    // (the first frame they appear, and again when they change) and applied by the lit shader to
    // the specular ambient light. Lit views with a perspective camera only; the debug view
    // Reflections turns it on. Off, or no probes in the list: nothing is created and the picture is
    // exactly the one without it.
    bool reflectionProbes = false;
    // Task 11.8b (render.ssr, render.ssr.max_steps, render.ssr.thickness, render.ssr.intensity,
    // decision 102): screen-space reflections. The lit shader marches the reflection ray through a
    // max depth pyramid of the pre-pass depth and reads the previous frame's colour where it hit;
    // where it misses or leaves the screen the probes and the environment stay. Lit views with a
    // perspective camera, the depth pre-pass and environment lighting only; the debug view Ssr
    // turns it on (the hit is reprojected with RenderCamera::previousViewProjection). Off: nothing
    // is created and the picture is exactly the one without it.
    bool ssr = false;
    uint32_t ssrMaxSteps = 48;
    float ssrThickness = 0.5f; // metres a ray may pass behind a surface and still hit it
    float ssrIntensity = 1.0f; // scales the traced light
    // Task 11.10 (render.fog and render.fog.*, decision 106): volumetric fog. A 160 x 90 x 64
    // froxel volume in the camera's view (exponential depth slices up to fogMaxDistance) is filled
    // with the density (height fog plus RenderList::fogVolumes), lit by the sun (cascaded shadow
    // maps), the clustered lights and the ambient light, reprojected over time and integrated front
    // to back; the lit shader (opaque and Blend materials) and the sky apply colour * T +
    // in-scattering. Lit views with a perspective camera only; the debug view Fog turns it on. Off:
    // nothing is created and the picture is exactly the one without it; on with density 0 it is the
    // same picture too.
    bool fog = false;
    float fogDensity = 0.02f; // extinction per metre at and below fogHeight (0 = no global fog)
    float fogHeight = 0.0f;   // world height (y) below which the global fog has its full density
    float fogHeightFalloff = 0.2f; // per metre above fogHeight (0 = no falloff)
    float fogAnisotropy = 0.3f; // Henyey-Greenstein g: > 0 scatters towards the light's direction
                                // of travel (looking at the sun is brighter)
    float fogColor[3] = {
        1.0f, 1.0f,
        1.0f}; // albedo of the global fog (what share of the light it scatters, per colour)
    float fogMaxDistance =
        100.0f; // metres where the volume ends (the fog keeps its value behind it)
    // Task 11.9c (render.lightmaps, decision 105): the lit shader takes the indirect diffuse light
    // of the draws with MeshDraw::lightmap >= 0 from the baked atlas lightmapTextures[lightmap] (V
    // = E / pi, multiplied by the albedo) instead of the image-based or constant ambient diffuse;
    // the specular term stays. The draw's mesh needs lightmap UVs (MeshData::lightmapUvs), the
    // atlas has to be a texture of this renderer; a draw whose atlas is missing (null handle, still
    // loading) or whose mesh has no UVs keeps the ambient light. Off, or no draw has a lightmap:
    // nothing is read and the picture is exactly the one without it. The debug view Lightmap turns
    // it on.
    bool lightmaps = false;
    std::span<const TextureHandle> lightmapTextures; // by lightmap index; only read in the frame
    // False holds the baking back (the scene is still loading); the probes already baked keep
    // working.
    bool probeBakeAllowed = true;
    uint32_t particleCapacity = 16384;
    float particleDeltaSeconds = 1.0f / 60.0f;
    // Task 10.5 (render.lod_bias, render.lod_force): level of detail of the colour pass. A draw
    // uses the coarsest of its levels whose error stays within one pixel on screen times 2^lodBias
    // (+1 = twice the error allowed). lodForce >= 0 uses that level (clamped to what the draw has;
    // 0 = never coarser).
    float lodBias = 0.0f;
    int lodForce = -1;
    // Task 10.3b: keep which instances (positions in RenderList::draws) were drawn, for
    // Renderer::readLastVisible (tests; costs a copy per frame).
    bool captureVisible = false;
    // Task 5.3: count the lit fragment invocations on the GPU (stats render.overdraw.fragments;
    // shows up two frames later, when the frame slot is reused). Costs an atomic per fragment, so
    // it is off by default.
    bool countOverdraw = false;
    // Task 2.9: textured quads, drawn after the meshes with the same camera and the same depth
    // buffer.
    std::span<const QuadDraw> quads;
    // Task 7.2: debug lines (DebugDraw::depthTested() / overlay()), pairs of vertices in world
    // space, drawn last in the scene pass (before post-processing, so they are tone mapped) with
    // the camera of `list`. The first set is hidden by geometry, the second is always on top. Not
    // drawn in the EntityId view. Needs RendererConfig::vfs.
    std::span<const DebugVertex> debugLines;
    std::span<const DebugVertex> debugLinesOverlay;
    // Task 2.12b: called once per frame between ImGui::NewFrame and ImGui::Render when
    // RendererConfig::ui is on; build windows with ImGui::Begin(...) in it (the caller includes
    // <imgui.h>).
    std::function<void()> ui;
    // Task 6.1: device input for the overlay (stok/render/ui_input.hpp), fed to ImGui just before
    // NewFrame. nullptr = the overlay gets none, as before. The pointer is scaled by the target
    // size over `uiWindowWidth` (the window's width in the units InputState reports; 0 = 1:1).
    const InputState *uiInput = nullptr;
    // Task 9.5: the game UI (RmlUi) as triangles in target pixels; must stay valid until
    // renderFrame returns. nullptr or empty = no `ui_rml` work.
    const UiLayer *uiLayer = nullptr;
    uint32_t uiWindowWidth = 0;
    float deltaSeconds = 1.0f / 60.0f; // ImGui's frame time (animations)
};

class STOK_API Renderer {
public:
    // nullptr and a readable message in `error` if the size is zero or too big for the device, a
    // resource cannot be created, or (with a vfs) a shader is missing or broken. The device must
    // outlive the renderer.
    static std::unique_ptr<Renderer> create(GpuDevice &device, const RendererConfig &config,
                                            std::string *error);
    ~Renderer(); // waits for the GPU to be idle, then frees the target and the readback buffer

    Renderer(const Renderer &) = delete;
    Renderer &operator=(const Renderer &) = delete;

    // Uploads the mesh to video memory (staging copy, finished when this returns) and gives it a
    // handle. Fails with a message for an empty mesh, an index past the last vertex, or a GPU
    // error. Needs RendererConfig::vfs (the mesh pipeline). Main thread only.
    MeshHandle createMesh(const MeshData &data, const std::string &name, std::string *error);
    // The GPU may still draw the mesh: its buffers are freed once the frames in flight are done.
    // False for a null or stale handle.
    bool destroyMesh(MeshHandle mesh);
    int64_t meshCount() const; // live meshes

    // Uploads the texels (and builds the mip chain) and gives the texture a handle. Fails with a
    // message for a zero size, a pixel array of the wrong size, a format that is not
    // Rgba8Srgb/Rgba8Unorm, too many textures (256 until the bindless table of Task 2.10), or a GPU
    // error. Needs RendererConfig::vfs. Main thread only.
    TextureHandle createTexture(const TextureData &data, const std::string &name,
                                std::string *error);
    // The GPU may still draw with it: freed once the frames in flight are done. False for a null or
    // stale handle.
    bool destroyTexture(TextureHandle texture);
    int64_t
    textureCount() const; // live textures (the renderer's own fallback textures are not counted)
    // Task 6.6: the id to hand to ImGui::Image (ImTextureID) to show the texture in the overlay, as
    // it looks (an sRGB texture is encoded again by the UI shader); 0 for a null or stale handle.
    // Valid until the texture is destroyed.
    uint64_t uiTextureId(TextureHandle texture) const;

    // Materials (Task 5.1). A material is a record in a GPU storage buffer, not a GPU object of its
    // own: creating, updating and destroying one is cheap (no allocation, no waiting), and a draw
    // uses it by handle. Every texture handle in `desc` must be live; a material must be destroyed
    // or updated before a texture it uses is destroyed (the slot of a destroyed texture is reused
    // after two frames). Fails with a message for a stale texture handle, a non-finite factor, a
    // cutoff outside 0..1, or a renderer without vfs.
    MaterialHandle createMaterial(const MaterialDesc &desc, const std::string &name,
                                  std::string *error);
    // Replaces the material in place; every draw that holds the handle shows the new version in the
    // next frame. False (and a message) for a stale handle or an invalid desc, which leaves the
    // material as it was.
    bool updateMaterial(MaterialHandle material, const MaterialDesc &desc,
                        std::string *error = nullptr);
    bool destroyMaterial(MaterialHandle material); // False for a null or stale handle; draws that
                                                   // still hold it are an error
    // The description a material was last created or updated with; nullptr for a null or stale
    // handle. Valid until the next call that creates, updates or destroys a material.
    const MaterialDesc *materialDesc(MaterialHandle material) const;
    int64_t materialCount() const; // live materials (the built-in default material is not counted)

    // Task 11.6: the particle effects RenderParticleEmitter::effect indexes (at most
    // MAX_PARTICLE_EFFECTS; the rest is ignored). Replaces the table at once; the particles in
    // flight keep flying with the new numbers. Main thread only.
    void setParticleEffects(std::span<const ParticleEffect> effects);

    // Runs one GPU frame (beginFrame ... endFrame) that draws `view` into the target. With
    // `captureForReadback` the target is also copied to the readback buffer, replacing the previous
    // capture. Main thread only.
    void renderFrame(const RenderView &view, bool captureForReadback);

    // Task 11.8a: bake the reflection probes again at the start of the next lit frame that has some
    // (id 0xFFFFFFFF = all of them; scene content that moved or changed since the first bake is not
    // noticed otherwise). The bake renders six extra frames per probe into a square target and
    // restores the size afterwards; it is outside the frame budget (stats
    // render.reflection_probes.bakeMs).
    void requestProbeBake(uint32_t id = 0xFFFFFFFFu);
    // The prefiltered map of the probe in `slot` (0 .. MAX_REFLECTION_PROBES - 1): mip `mip` as six
    // size x size faces (+X -X +Y -Y +Z -Z, RGBA floats, row 0 at the top), for tests. Waits for
    // the GPU. False and a message if that slot was never baked.
    bool readProbeMap(uint32_t slot, uint32_t mip, std::vector<float> *rgba, uint32_t *size,
                      std::string *error);

    // The picture of the last frame rendered with captureForReadback, as the 8-bit sRGB RGBA a PNG
    // holds. Waits until the GPU is idle. False and a message if no frame was captured yet.
    bool readLastCapture(ImageRgba8 *out, std::string *error);
    // The same frame before the blit to the 8-bit target (Task 2.11): width() * height() * 4 linear
    // floats (R, G, B, A, row 0 at the top), as drawn into the RGBA16F scene target, so values
    // above 1.0 are still there. Waits until the GPU is idle.
    bool readLastHdrCapture(std::vector<float> *rgba, std::string *error);
    // Task 10.3b: which draws of the last frame rendered with RenderView::captureVisible reached
    // the colour pass (one byte per position in RenderList::draws: 1 = recorded or, with
    // render.gpu_cull, passed the GPU test; shadow-only and hidden draws are 0). Waits until the
    // GPU is idle.
    bool readLastVisible(std::vector<uint8_t> *flags, std::string *error);
    // Task 5.7: one mip level of a precomputed environment map (see EnvironmentMap), as linear
    // floats; `size` gets its side in texels. Waits until the GPU is idle. False and a message if
    // the maps were never computed (no lit frame with an environment yet) or the mip does not
    // exist.
    bool readEnvironmentMap(EnvironmentMap map, uint32_t mip, std::vector<float> *rgba,
                            uint32_t *size, std::string *error);
    // Task 5.8: an image of the post chain as linear floats (see PostImage); width and height get
    // its size. Waits until the GPU is idle. False and a message if the chain never ran for that
    // image (bloom: strength > 0; exposure: autoExposure on) or the mip does not exist.
    bool readPostImage(PostImage image, uint32_t mip, std::vector<float> *rgba, uint32_t *width,
                       uint32_t *height, std::string *error);

    uint32_t width() const;
    uint32_t height() const;
    int64_t framesRendered() const;
    int64_t capturesTaken() const;  // readLastCapture calls that succeeded
    int64_t drawCallsTotal() const; // Task 10.0: vkCmdDraw* calls so far (the perf recorder takes
                                    // the difference per frame)
    int64_t trianglesDrawnTotal() const; // triangles drawn so far

    // Sets counters render.frames, render.width, render.height, render.captures, render.resizes,
    // render.targetBytes, render.drawCalls, render.meshes, render.triangles (drawn so far),
    // render.textures, render.quads (drawn so far), render.lights (submitted so far),
    // render.hdrBytes, render.ui (1 = overlay on), render.uiDraws (draw calls so far),
    // render.uiVertices (last frame), render.materials (live), render.materialBufferBytes (the GPU
    // material buffers of all frames in flight), render.drawBufferBytes (the per-frame draw data
    // buffers), render.lights.shaded (lights shaded so far, one per light per frame),
    // render.lights.dropped (over MAX_SHADED_LIGHTS), render.draws.opaque, render.draws.blend (mesh
    // draws of the last frame, by kind), render.sceneBufferBytes, render.depth_prepass (1 = the
    // last frame had the pre-pass), render.overdraw.fragments (lit fragment invocations of the last
    // counted frame whose slot was reused; 0 until then), render.overdraw.pixels (target pixels),
    // render.depthPrepass.draws (draws of the last pre-pass), render.graph.passes / .barriers /
    // .transients / .culled (Task 5.4b, the last frame's render graph), render.shadow.cascades (0 =
    // no shadow pass in the last frame), render.shadow.casters (draws that cast),
    // render.shadow.draws (casters x cascades recorded), render.shadow.size, render.shadow.mapBytes
    // (Task 5.5), render.shadow.atlas_lights (lights shadowed through the atlas), .atlas_tiles
    // (tiles drawn), .atlas_dropped (lights that did not fit), .atlas_draws (casters x tiles
    // recorded), .atlas_size, .atlas_bytes and gpu.pass.shadow_atlas.us (Task 5.6).
    void reportStats(FrameStats &stats) const;

    struct Impl;

private:
    explicit Renderer(std::unique_ptr<Impl> impl);
    void bakeReflectionProbes(const RenderView &view); // Task 11.8a: at the start of renderFrame
    std::unique_ptr<Impl> impl_;
};

// render.width and render.height (the offscreen target size the player uses, read at startup),
// render.clear_color (string "r g b" or "r g b a", linear) and render.test_triangle (bool) and
// render.test_cube (bool), render.camera_position and render.camera_target ("x y z", Task 3.3b),
// render.debug_view (none|normals|base_color), render.exposure and render.ambient (Task 5.2),
// render.shadow, render.shadow.size, .distance, .lambda, .normal_bias, .depth_bias, .pcf and
// .stabilize (Task 5.5), render.shadow.atlas_size, .atlas_tile, .atlas_budget and .atlas_view
// (Task 5.6). Safe to call twice.
STOK_API void registerRenderCVars(CVarRegistry &registry);
// Parses a render.debug_view value (see debugViewName).
STOK_API bool parseDebugView(const std::string &text, DebugView *out, std::string *error);
// Parses a render.environment value (Task 5.7): "off", "sky", "color r g b" or the virtual path of
// a .hdr file. Sets `out->mode` (and the colour); for a path the mode is Hdri and `hdriPath` gets
// the path (the caller loads and decodes the file). False and a message in `error` otherwise.
STOK_API bool parseEnvironment(const std::string &text, EnvironmentSettings *out,
                               std::string *hdriPath, std::string *error);
// Parses a render.tonemap value (Task 5.8): "none", "reinhard", "aces" or "neutral".
STOK_API bool parseTonemap(const std::string &text, Tonemap *out, std::string *error);
// Parses a vec3 cvar value ("x y z"); false and a message in `error` otherwise.
STOK_API bool parseVec3(const std::string &text, float out[3], std::string *error);
// Parses a render.clear_color value; false and a message in `error` when it is not 3 or 4 numbers
// in 0..1.
STOK_API bool parseClearColor(const std::string &text, float out[4], std::string *error);
// Parses a render.fog.color value (Task 11.10): three numbers in 0..1; false and a message in
// `error` otherwise.
STOK_API bool parseFogColor(const std::string &text, float out[3], std::string *error);

} // namespace stok
