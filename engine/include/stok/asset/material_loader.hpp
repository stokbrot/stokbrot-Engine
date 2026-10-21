#pragma once

#include "stok/core/guid.hpp"
#include "stok/asset/material_asset.hpp"
#include "stok/core/export.hpp"

#include <string>

// Synchronous material loading for the player (Task 3.5); the asset manager of Task 3.6 replaces the callers.

namespace stok {

class Vfs;

// Reads cache://cooked/<guid>.stok through the VFS and validates it (cooked header, asset type Material, payload).
STOK_API bool loadCookedMaterial(Vfs &vfs, Guid guid, MaterialData *out, std::string *error);

} // namespace stok
