#pragma once

#include "stok/core/export.hpp"
#include "stok/core/handle.hpp"
#include "stok/core/image.hpp"
#include "stok/gpu/gpu_device.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

// The renderer facade: what the player, the editor and tests talk to. It owns the frame (GpuDevice begin/end), the
// offscreen colour target and the screenshot readback; no Vulkan type is visible here. Everything it draws goes into an
// offscreen image, which works without a window or swapchain (presentation is Task 2.5).
//
//   auto renderer = Renderer::create(device, {.width = 1280, .height = 720}, &error);
//   renderer->renderFrame({.clearColor = {0.1f, 0.2f, 0.4f, 1.0f}}, /*captureForReadback=*/true);
//   ImageRgba8 picture;
//   renderer->readLastCapture(&picture, &error);   // waits for the GPU
//   writePng("shot.png", picture, &error);

namespace stok {

class CVarRegistry;
class FrameStats;
class Vfs;

struct RendererConfig {
    uint32_t width = 1280; // size of the offscreen target in pixels
    uint32_t height = 720;
    // Where shaders (engine://shaders/<name>.spv) are read from and the pipeline cache (cache://pipeline_cache.bin) is loaded
    // from and saved to. Without it the renderer can only clear. Must outlive the renderer.
    Vfs *vfs = nullptr;
    // Upper limit of the Anisotropic sampler (Task 2.9); clamped to what the GPU supports. 1 turns anisotropic filtering off.
    uint32_t maxAnisotropy = 16;
    // Task 2.12b: creates a Dear ImGui context (themed, stok/render/ui_theme.hpp) and draws RenderView::ui on top of every frame,
    // after the blit, in the 8-bit target. Needs vfs. The ImGui context is the current one while RenderView::ui runs.
    bool ui = false;
};

// A mesh for the renderer (Task 2.7, vertex format since Task 3.3b): the engine vertex of stok/asset/mesh_format.hpp (ModelVertex, the
// same 48 bytes; the render module cannot include asset, so the layout is repeated here and asserted equal where both are visible),
// pulled from a buffer by address (no vertex input state), 32-bit indices, triangle list. Counter-clockwise triangles (seen from
// outside, Y up) are front faces.
struct MeshVertex {
    float position[3];
    float normal[3];
    float uv[2]; // glTF convention, origin top left
    float tangent[4];
};
static_assert(sizeof(MeshVertex) == 48, "shaders/mesh.slang reads the vertices as 12 floats each");
struct MeshData {
    std::vector<MeshVertex> vertices;
    std::vector<uint32_t> indices;
};
struct MeshTag;
using MeshHandle = Handle<MeshTag>; // null/stale handles are harmless: destroyMesh returns false

// A texture for the renderer (Task 2.9): tightly packed RGBA8, row 0 at the top (or, Task 3.4a, a block-compressed mip chain). Colour data
// (albedo, emissive) is Rgba8Srgb (BC1/BC3/BC7 sRGB), data (normals, roughness, masks) is Rgba8Unorm (BC4/BC5 and the unorm variants)
// (CONVENTIONS). With generateMips the full chain down to 1x1 is built on the GPU.
struct TextureData {
    uint32_t width = 0;
    uint32_t height = 0;
    GpuFormat format = GpuFormat::Rgba8Srgb;
    std::vector<uint8_t> pixels;
    bool generateMips = true;
    // Task 3.4a: 0 = `pixels` are the texels of mip 0 and `generateMips` decides how many levels there are. Above 0 = `pixels` is the
    // whole precomputed chain of that many levels (level 0 first, each tightly packed: gpuImageChainBytes) and nothing is generated.
    // Block-compressed formats (BC1..BC7) need this; their width and height must be multiples of 4.
    uint32_t mipLevels = 0;
};
struct TextureTag;
using TextureHandle = Handle<TextureTag>; // null/stale handles are harmless: destroyTexture returns false

// Task 4.3a: visibility of a draw (MeshDraw::flags). ShadowOnly draws are skipped by the colour pass. OwnerOnly (first-person arms) and
// HiddenFromOwner (the player's own body) need a view owner; there is none yet, so both are drawn until the first-person camera exists.
enum DrawFlags : uint32_t {
    DRAW_OWNER_ONLY = 1u << 0,
    DRAW_HIDDEN_FROM_OWNER = 1u << 1,
    DRAW_SHADOW_ONLY = 1u << 2,
    DRAW_CASTS_SHADOW = 1u << 3,
};

// One draw of (a range of) a mesh, unlit (Task 3.3b): colour = baseColor * texture (when there is one). A cooked model is one mesh
// with a draw per submesh and instance.
struct MeshDraw {
    MeshHandle mesh;
    float model[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}; // column-major, object -> world
    float baseColor[4] = {1.0f, 1.0f, 1.0f, 1.0f};                       // linear factor
    TextureHandle texture;                                                // null = untextured; sampled with the Trilinear sampler
    uint32_t firstIndex = 0;                                              // the range drawn: indexCount 0 = from firstIndex to the end
    uint32_t indexCount = 0;
    int32_t vertexOffset = 0; // added to every index (a submesh of a shared vertex array)
    // Test aid: multiplies the colour by one that depends on the face normal (+X red, -X cyan, +Y green, -Y magenta, +Z blue,
    // -Z yellow, from the object-space normal), so the flat-coloured test cube needs no vertex colours.
    bool axisColors = false;
    // Material state (Task 3.5). alphaCutoff > 0 discards fragments whose alpha (baseColor.a times the texture's alpha) is below it
    // (alpha mask; quantised to 1/255); 0 = opaque. doubleSided draws both faces (the default culls back faces).
    float alphaCutoff = 0.0f;
    bool doubleSided = false;
    // Task 4.3a: the object -> world matrix at the start of the current fixed tick (the extraction fills it from the transform's
    // `previous`); nothing reads it before motion vectors (Phase 5). Leave it as the identity when nothing moves.
    float previousModel[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    uint32_t flags = DRAW_CASTS_SHADOW; // DrawFlags
};

// How a texture is read. All of them repeat outside 0..1.
enum class SamplerKind {
    Nearest,           // nearest texel, nearest mip
    LinearNoMips,      // bilinear on mip 0 only: what minification looks like without mipmaps (aliasing)
    Trilinear,         // bilinear, blended between mips
    Anisotropic,       // trilinear plus anisotropic filtering (RendererConfig::maxAnisotropy)
    LinearMipNearest,  // bilinear, but the mip is picked, not blended: the mip transitions show
    Count_
};

// A unit quad in the XY plane (corners at +-0.5, facing +Z, texture row 0 at +Y) drawn with `texture`. uvScale repeats the texture.
struct QuadDraw {
    TextureHandle texture;
    SamplerKind sampler = SamplerKind::Trilinear;
    float model[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    float uvScale[2] = {1.0f, 1.0f};
};

// Task 3.3b: what the mesh pass shows instead of the base colour.
enum class DebugView { None, Normals }; // Normals: the world-space normal as colour (n * 0.5 + 0.5)

// Task 4.3a: the renderer's only picture of the scene. The extraction (runtime module, Task 4.3b) fills it from the world every frame; test
// scenes and the player's debug model fill it by hand. The renderer never sees entities or components.
struct RenderCamera {
    // Column-major, world -> Vulkan clip space (y down, reversed-Z depth 0..1: stok/render/camera.hpp). The shader's matrix is
    // viewProjection * model. previousViewProjection is the one of the previous frame (motion vectors, Phase 5).
    float viewProjection[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    float previousViewProjection[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
};

enum class LightType : uint8_t { Directional, Point, Spot };

// Stored and counted (render.lights) but not shaded before Phase 5.
struct RenderLight {
    LightType type = LightType::Point;
    float position[3] = {0, 0, 0};
    float direction[3] = {0, -1, 0}; // directional and spot: the way the light travels
    float color[3] = {1, 1, 1};      // linear
    float intensity = 1.0f;
    float range = 10.0f;
    bool castsShadows = false;
};

struct RenderList {
    RenderCamera camera;
    // Meshes drawn after the clear (and the triangle). Depth is tested against a D32 buffer cleared to 0 with GREATER, so the
    // order of the draws does not matter (Task 2.8).
    std::span<const MeshDraw> draws;
    std::span<const RenderLight> lights;
};

struct RenderView {
    // Linear RGBA. The target is sRGB, so the stored 8-bit values are the sRGB encoding of this colour:
    // (0.5, 0.5, 0.5) reads back as 188.
    float clearColor[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    // Task 2.6: the hard-coded triangle of shaders/triangle.slang (needs RendererConfig::vfs). Goes away with the first scene pass.
    bool drawTestTriangle = false;
    // Task 4.3a: the camera, the mesh draws and the lights (formerly viewProjection and meshes).
    RenderList list;
    DebugView debugView = DebugView::None;
    // Task 2.9: textured quads, drawn after the meshes with the same camera and the same depth buffer.
    std::span<const QuadDraw> quads;
    // Task 2.12b: called once per frame between ImGui::NewFrame and ImGui::Render when RendererConfig::ui is on; build windows
    // with ImGui::Begin(...) in it (the caller includes <imgui.h>). No input reaches ImGui yet (the editor feeds it in Phase 9).
    std::function<void()> ui;
    float deltaSeconds = 1.0f / 60.0f; // ImGui's frame time (animations)
};

class STOK_API Renderer {
  public:
    // nullptr and a readable message in `error` if the size is zero or too big for the device, a resource cannot be created, or
    // (with a vfs) a shader is missing or broken.
    // The device must outlive the renderer.
    static std::unique_ptr<Renderer> create(GpuDevice &device, const RendererConfig &config, std::string *error);
    ~Renderer(); // waits for the GPU to be idle, then frees the target and the readback buffer

    Renderer(const Renderer &) = delete;
    Renderer &operator=(const Renderer &) = delete;

    // Uploads the mesh to video memory (staging copy, finished when this returns) and gives it a handle. Fails with a message for
    // an empty mesh, an index past the last vertex, or a GPU error. Needs RendererConfig::vfs (the mesh pipeline). Main thread only.
    MeshHandle createMesh(const MeshData &data, const std::string &name, std::string *error);
    // The GPU may still draw the mesh: its buffers are freed once the frames in flight are done. False for a null or stale handle.
    bool destroyMesh(MeshHandle mesh);
    int64_t meshCount() const; // live meshes

    // Uploads the texels (and builds the mip chain) and gives the texture a handle. Fails with a message for a zero size, a pixel
    // array of the wrong size, a format that is not Rgba8Srgb/Rgba8Unorm, too many textures (256 until the bindless table of
    // Task 2.10), or a GPU error. Needs RendererConfig::vfs. Main thread only.
    TextureHandle createTexture(const TextureData &data, const std::string &name, std::string *error);
    // The GPU may still draw with it: freed once the frames in flight are done. False for a null or stale handle.
    bool destroyTexture(TextureHandle texture);
    int64_t textureCount() const; // live textures

    // Runs one GPU frame (beginFrame ... endFrame) that draws `view` into the target. With `captureForReadback` the target
    // is also copied to the readback buffer, replacing the previous capture. Main thread only.
    void renderFrame(const RenderView &view, bool captureForReadback);

    // The picture of the last frame rendered with captureForReadback, as the 8-bit sRGB RGBA a PNG holds. Waits until the
    // GPU is idle. False and a message if no frame was captured yet.
    bool readLastCapture(ImageRgba8 *out, std::string *error);
    // The same frame before the blit to the 8-bit target (Task 2.11): width() * height() * 4 linear floats (R, G, B, A, row 0 at
    // the top), as drawn into the RGBA16F scene target, so values above 1.0 are still there. Waits until the GPU is idle.
    bool readLastHdrCapture(std::vector<float> *rgba, std::string *error);

    uint32_t width() const;
    uint32_t height() const;
    int64_t framesRendered() const;
    int64_t capturesTaken() const; // readLastCapture calls that succeeded

    // Sets counters render.frames, render.width, render.height, render.captures, render.resizes, render.targetBytes, render.drawCalls,
    // render.meshes, render.triangles (drawn so far), render.textures, render.quads (drawn so far), render.lights (submitted so far),
    // render.hdrBytes, render.ui (1 = overlay on), render.uiDraws (draw calls so far), render.uiVertices (last frame).
    void reportStats(FrameStats &stats) const;

    struct Impl;

  private:
    explicit Renderer(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

// render.width and render.height (the offscreen target size the player uses, read at startup), render.clear_color
// (string "r g b" or "r g b a", linear) and render.test_triangle (bool) and render.test_cube (bool), render.camera_position and
// render.camera_target ("x y z", Task 3.3b), render.debug_view (none|normals). Safe to call twice.
STOK_API void registerRenderCVars(CVarRegistry &registry);
// Parses a render.debug_view value ("none" or "normals").
STOK_API bool parseDebugView(const std::string &text, DebugView *out, std::string *error);
// Parses a vec3 cvar value ("x y z"); false and a message in `error` otherwise.
STOK_API bool parseVec3(const std::string &text, float out[3], std::string *error);
// Parses a render.clear_color value; false and a message in `error` when it is not 3 or 4 numbers in 0..1.
STOK_API bool parseClearColor(const std::string &text, float out[4], std::string *error);

} // namespace stok
