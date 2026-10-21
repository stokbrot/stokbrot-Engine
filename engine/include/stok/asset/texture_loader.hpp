#pragma once

#include "stok/core/guid.hpp"
#include "stok/core/export.hpp"
#include "stok/render/renderer.hpp"

#include <string>

// Synchronous texture loading for the player (Task 3.4b); the asset manager of Task 3.6 replaces the callers.

namespace stok {

class Vfs;

// Reads cache://cooked/<guid>.stok through the VFS, validates it (cooked header, asset type Texture, payload) and fills `out` for
// Renderer::createTexture: the BC format and the precomputed mip chain. False and a message naming the GUID otherwise.
STOK_API bool loadCookedTexture(Vfs &vfs, Guid guid, TextureData *out, std::string *error);

} // namespace stok
