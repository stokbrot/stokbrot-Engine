#pragma once

#include "stok/core/guid.hpp"
#include "stok/asset/material_asset.hpp"
#include "stok/core/export.hpp"
#include "stok/render/renderer.hpp"

#include <string>

// Synchronous material loading for the player (Task 3.5); the asset manager of Task 3.6 replaces the callers.

namespace stok {

class Vfs;

// Reads cache://cooked/<guid>.stok through the VFS and validates it (cooked header, asset type Material, payload).
STOK_API bool loadCookedMaterial(Vfs &vfs, Guid guid, MaterialData *out, std::string *error);

// The renderer's material (Task 5.1) for a cooked one: factors, alpha mode (a Mask cutoff of 0 becomes 1/255, the smallest the GPU
// tells apart) and double-sidedness from `data`, `textures` (in MaterialTexture order, null = none) as given.
STOK_API MaterialDesc makeMaterialDesc(const MaterialData &data, const TextureHandle (&textures)[MATERIAL_TEXTURE_COUNT]);

} // namespace stok
