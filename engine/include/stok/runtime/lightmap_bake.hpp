#pragma once

#include "stok/core/export.hpp"
#include "stok/render/lightmap_baker.hpp"
#include "stok/scene/reflection.hpp"
#include "stok/scene/world.hpp"

#include <filesystem>
#include <string>

// Task 11.9b (decision 104): bakes the static meshes of a loaded scene. The glue between the world (static MeshRenderer entities, lights), the
// cooked assets (models with lightmap UVs, materials, base colour textures) and the render-side baker (render/lightmap_baker.hpp).
//
//   1. runs the cooker over the project (incremental) so the cooked models are there;
//   2. collects every Static MeshRenderer whose model has lightmap UVs (receivers) and the other static, unskinned meshes (occluders);
//   3. bakes (needs a GpuDevice created with GpuDeviceConfig::rayQuery);
//   4. writes each atlas as an RGBE `.hdr` + `.meta` under <project>/assets/lightmaps/<scene>/, cooks them (BC6H), writes
//      `<scene>.lightmaps.json` (the scene's lightmap list) and sets MeshRenderer::lightmap / lightmapScaleOffset in the world.
// The caller saves the scene (saveSceneToFile) afterwards when `report->bakedRenderers > 0`.

namespace stok {

struct SceneLightmapBakeOptions {
    std::filesystem::path projectRoot;  // the folder of the .stokproj (real path)
    std::filesystem::path scenePath;    // the scene file that was loaded (real path; names the output folder and the sidecar)
    std::filesystem::path cookerPath;   // stok_cooker executable; empty = skip cooking (models and the atlases must be cooked already)
    LightmapBakeSettings settings;
    double texelDensity = 1.0;          // multiplies the size of every instance's lightmap
    EnvironmentSettings environment;
};

struct SceneLightmapBakeReport {
    LightmapBakeStats stats;
    int64_t bakedRenderers = 0;          // MeshRenderer entities that got a lightmap
    int64_t occluders = 0;               // static meshes without lightmap UVs that only block and bounce light
    int64_t lights = 0;
    std::vector<std::filesystem::path> atlasFiles; // the .hdr sources written
    std::filesystem::path sidecar;       // <scene>.lightmaps.json
};

// `world` must hold the scene with its transforms computed (updateTransforms). Every MeshRenderer::lightmap is reset to -1 first.
STOK_API bool bakeSceneLightmaps(GpuDevice &device, Vfs &vfs, World &world, const SceneLightmapBakeOptions &options, SceneLightmapBakeReport *report,
                                 std::string *error);

// Encodes a linear RGB float image (rows top to bottom) as a Radiance .hdr (flat RGBE pixels); exposed for tests.
STOK_API std::string encodeRadianceHdr(uint32_t width, uint32_t height, const std::vector<float> &rgb);

} // namespace stok
