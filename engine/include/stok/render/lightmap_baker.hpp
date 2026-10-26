#pragma once

// Task 11.9b (decision 104): the GPU lightmap baker. It takes plain geometry in world space (the `runtime` module collects it from the scene and
// the assets; this header knows no ECS and no asset type), packs the baked instances into square power-of-two atlases, rasterises their second UV
// set on the CPU into a per-texel world position and normal, traces the light on the GPU (VK_KHR_acceleration_structure + VK_KHR_ray_query, a compute
// shader: shaders/lightmap_bake.slang), denoises on the CPU (edge-aware a-trous) and dilates the charts into their padding.
//
// The stored value of a texel is V = E / pi, the cosine-weighted mean of the radiance arriving at the surface (linear, scene-referred, sRGB-free).
// The lit shader (Task 11.9c) multiplies it by the albedo, so indirect light is `albedo * V`, the same units as the direct light of pbr.slang.
//
// Only a GpuDevice created with GpuDeviceConfig::rayQuery (and GpuDeviceInfo::rayQuery true) can bake; bakeLightmaps refuses any other.

#include "stok/core/export.hpp"
#include "stok/render/renderer.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace stok {

class CVarRegistry;
class FrameStats;
class GpuDevice;
class Vfs;

// lightmap.bake.samples, .bounces, .seed, .denoise, .atlas_size, .texel_density (Task 11.9b).
STOK_API void registerLightmapCVars(CVarRegistry &registry);

// What a surface looks like to the light that bounces off it.
struct LightmapBakeMaterial {
    float baseColor[3] = {1.0f, 1.0f, 1.0f}; // linear albedo factor; the texture (if any) multiplies it
    float emissive[3] = {0.0f, 0.0f, 0.0f};  // radiance the surface sends out
    int32_t texture = -1;                    // index into LightmapBakeInput::textures, -1 = none
};

// One triangle soup in world space. Every geometry is an occluder and a bounce surface; with `instance` >= 0 and uv1 it is also a receiver whose
// light is written into that instance's lightmap.
struct LightmapBakeGeometry {
    std::vector<float> positions; // 3 per vertex, world space
    std::vector<float> normals;   // 3 per vertex, world space (unit); may be empty (the face normal is used)
    std::vector<float> uv0;       // 2 per vertex (the albedo texture); may be empty
    std::vector<float> uv1;       // 2 per vertex, 0..1 inside the instance's own atlas (the cooked lightmap UVs); empty = not a receiver
    std::vector<uint32_t> indices; // 3 per triangle, into the arrays above
    uint32_t material = 0;         // index into LightmapBakeInput::materials
    int32_t instance = -1;         // index into LightmapBakeInput::instances, -1 = no lightmap
};

// One thing that gets a lightmap: a rectangle of width x height texels (its geometries' uv1 cover 0..1 of it).
struct LightmapBakeInstance {
    uint32_t width = 0;
    uint32_t height = 0;
};

struct LightmapBakeSettings {
    uint32_t samples = 256;      // paths per texel
    uint32_t bounces = 3;        // surface hits per path
    uint32_t seed = 1337;        // the same seed gives the same atlases bit for bit (on one device and driver)
    uint32_t maxAtlasSize = 2048; // side of the largest atlas; more atlases are made when the instances do not fit
    bool denoise = true;
};

struct LightmapBakeInput {
    std::vector<LightmapBakeGeometry> geometries;
    std::vector<LightmapBakeInstance> instances;
    std::vector<LightmapBakeMaterial> materials;
    std::vector<const TextureData *> textures; // base colour textures (at most 32 are used); the pointers stay valid during the call
    std::vector<RenderLight> lights;
    EnvironmentSettings environment;           // Off = no sky, Color = a constant, Sky = the procedural sky (an HDRI is treated as Color)
    LightmapBakeSettings settings;
};

// Where an instance ended up. uv in the atlas = uv1 * (scaleOffset.xy) + scaleOffset.zw (what MeshRenderer::lightmapScaleOffset holds).
struct LightmapPlacement {
    int32_t atlas = -1;
    uint32_t x = 0, y = 0, width = 0, height = 0; // texels
    float scaleOffset[4] = {1, 1, 0, 0};
};

struct LightmapAtlasResult {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<float> rgb; // width * height * 3, row 0 at the top (v = 0), V = E / pi
};

struct LightmapBakeStats {
    double totalMs = 0.0;
    double packMs = 0.0;
    double rasterMs = 0.0;
    double accelerationMs = 0.0; // BLAS and TLAS
    double traceMs = 0.0;
    double denoiseMs = 0.0;
    int64_t texels = 0;    // texels that carry a surface (before the dilation)
    int64_t rays = 0;      // rays the GPU traced (paths and shadow rays)
    int64_t atlases = 0;
    int64_t triangles = 0;
    int64_t instances = 0;
    int64_t samples = 0;
};

struct LightmapBakeResult {
    std::vector<LightmapAtlasResult> atlases;
    std::vector<LightmapPlacement> placements; // one per LightmapBakeInput::instances entry
    LightmapBakeStats stats;
};

// Packs rectangles (with a margin around each) into atlases; exposed for tests. `sizes` are texel sizes; the result has one placement per
// entry and the sizes of the atlases (power of two, at least 4). False and a message if a rectangle cannot fit in `maxAtlasSize`.
struct LightmapPacking {
    std::vector<LightmapPlacement> placements;
    std::vector<std::pair<uint32_t, uint32_t>> atlasSizes;
};
STOK_API bool packLightmapRects(const std::vector<LightmapBakeInstance> &sizes, uint32_t maxAtlasSize, LightmapPacking *out, std::string *error);

// Needs a device with GpuDeviceInfo::rayQuery; otherwise false and a message. Blocks until the GPU is done. Log category "lightmap".
STOK_API bool bakeLightmaps(GpuDevice &device, Vfs &vfs, const LightmapBakeInput &input, LightmapBakeResult *out, std::string *error);

// lightmaps.bake_ms, lightmaps.texels, lightmaps.rays, lightmaps.atlases (and the phase times) into the run statistics.
STOK_API void publishLightmapStats(const LightmapBakeStats &stats, FrameStats &out);

} // namespace stok
