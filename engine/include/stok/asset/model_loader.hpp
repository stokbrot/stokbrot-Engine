#pragma once

#include "stok/core/guid.hpp"
#include "stok/asset/model_asset.hpp"
#include "stok/core/export.hpp"
#include "stok/render/renderer.hpp"

#include <optional>
#include <string>
#include <vector>

// Synchronous model loading for the player (Task 3.3b); the asset manager of Task 3.6 replaces the callers.

namespace stok {

class Vfs;

// Reads cache://cooked/<guid>.stok through the VFS and validates it (cooked header, asset type Model, payload).
// nullopt and a message naming the GUID otherwise.
STOK_API std::optional<ModelData> loadCookedModel(Vfs &vfs, Guid guid, std::string *error);

// A model on the GPU: one renderer mesh holding every vertex and index, and one draw per (instance, submesh) at LOD 0.
struct UploadedModel {
    MeshHandle mesh;
    std::vector<MeshDraw> draws; // model space; each draw holds the material of its slot, a flat debug colour until applyModelMaterials
    std::vector<uint32_t> drawMaterialSlots; // the glTF material slot of each draw (MODEL_NO_MATERIAL: none)
    std::vector<MaterialHandle> materials;   // owned by the model: one per material slot its draws use (destroyModel frees them)
    std::vector<TextureHandle> textures;     // owned by the model: the textures applyModelMaterials created (destroyModel frees them)
    std::shared_ptr<const ModelData> skinModel; // Task 9.4: a skinned model's joints and clips (a ModelData holding only those), else null
};

// The debug colour of a material slot (linear): a fixed palette, light grey for NO_MATERIAL.
STOK_API void modelDebugColor(uint32_t materialSlot, float out[4]);

// Replaces the debug colours with the cooked materials of the model (sub-assets of `modelGuid`, see modelMaterialGuid): factors, the five
// textures, alpha mode and double-sidedness, by updating the material of each slot in place. A slot whose material cannot be loaded keeps
// the debug colour, a texture that cannot be loaded is left out; both log a warning; `loadedMaterials` / `missingMaterials` (optional)
// count the slots. Blend materials draw opaque until Task 5.2.
STOK_API void applyModelMaterials(Renderer &renderer, Vfs &vfs, Guid modelGuid, UploadedModel *model, int *loadedMaterials,
                                  int *missingMaterials);

// `lightmapUvs` (Task 11.9c): also uploads the model's lightmap UVs (8 bytes per vertex) when it has them; off, they stay on the CPU side.
STOK_API bool uploadModel(Renderer &renderer, const ModelData &model, const std::string &name, UploadedModel *out, std::string *error,
                          bool lightmapUvs = false);
STOK_API void destroyModel(Renderer &renderer, UploadedModel &model);

} // namespace stok
