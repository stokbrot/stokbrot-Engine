#pragma once

#include "importers/texture_importer.hpp"
#include "stok/core/guid.hpp"
#include "stok/asset/material_asset.hpp"
#include "stok/asset/model_asset.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace stok {

class Vfs;

// The glTF model importer (fastgltf + meshoptimizer). This code lives in the cooker side only: no engine or player
// target links it (a ctest check enforces that).
//
// Settings (the "settings" object of the model's .meta; every key is optional):
//   "lodRatios": [0.5, 0.25]   the triangle count of each extra LOD level relative to level 0; strictly decreasing,
//                              each in (0, 1), at most MODEL_MAX_LODS - 1 entries; [] means level 0 only
//   "lightmapTexelsPerMeter": 8   Task 11.9a: the lightmap texel density the xatlas unwrap aims for (model space, the first instance's scale
//                              applied), 0 to 1024; 0 = no lightmap UVs. Skinned models never get any. An atlas over 8192 texels a side
//                              is shrunk to fit.
//   "lightmapPadding": 2       texels kept free around every chart (0 to 16)
struct ModelImportSettings {
    std::vector<float> lodRatios{0.5f, 0.25f};
    float lightmapTexelsPerMeter = 8.0f;
    uint32_t lightmapPadding = 2;

    // `settingsJson` is the compact JSON object from AssetRecord::settings ("" or "{}" gives the defaults).
    static bool parse(std::string_view settingsJson, ModelImportSettings *out, std::string *error);
};

struct ModelImportStats {
    int64_t meshes = 0;
    int64_t submeshes = 0;
    int64_t instances = 0;
    int64_t sourceVertices = 0;   // before welding identical vertices
    int64_t vertices = 0;         // in the cooked model
    int64_t trianglesPerLod[MODEL_MAX_LODS] = {};
    int64_t generatedNormals = 0; // submeshes whose normals were computed because the source had none
    int64_t missingTangents = 0;  // submeshes cooked without tangents
    int64_t lightmapCharts = 0;   // Task 11.9a: 0 without lightmap UVs
    int64_t lightmapSplitVertices = 0; // vertices the unwrap added by splitting along chart borders
    uint32_t lightmapWidth = 0, lightmapHeight = 0; // the atlas, in texels
    double lightmapMs = 0.0;      // part of importMs
    double importMs = 0.0;
};

// The materials of a glTF model and the images they use, as sub-assets (Task 3.5). Material i of the glTF becomes
// modelMaterialGuid(modelGuid, i); an image used by a material becomes modelImageGuid(modelGuid, role, imageIndex), cooked as a texture
// of the kind that fits its role (base colour and emissive: color, normal: normal, metallic-roughness: data, occlusion: mask).
struct ModelImageJob {
    Guid guid;
    TextureKind kind = TextureKind::Color;
    std::string name;           // for messages, e.g. "project://assets/a.glb#image 2"
    std::vector<uint8_t> bytes; // the encoded png/jpg
};
struct ModelMaterials {
    std::vector<MaterialData> materials; // by glTF material index; textures already hold the sub-asset GUIDs
    std::vector<ModelImageJob> images;   // one per distinct (image, role)
};

// Reads the glTF/GLB at `sourcePath` (a virtual path) and any external buffers next to it through `vfs`, and builds the
// cooked model. Deterministic: the same source and settings give an identical ModelData. Non-triangle primitives are
// skipped with a warning. Returns false and an explanation on any problem (unreadable or invalid glTF, a primitive
// without positions, an index out of range, ...). With `materials`, the glTF materials and their images are converted too (needs the
// model's own GUID to derive the sub-asset GUIDs); an image that cannot be read is an error.
bool importModel(const Vfs &vfs, std::string_view sourcePath, const ModelImportSettings &settings, ModelData *out,
                 ModelImportStats *stats, std::string *error, ModelMaterials *materials = nullptr, Guid modelGuid = {});

} // namespace stok
