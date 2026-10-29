#pragma once

#include "stok/asset/material_asset.hpp"
#include "stok/asset/material_source.hpp"

#include <string>
#include <string_view>

namespace stok {

class Vfs;

// The `.mat` importer: the parse and the canonical text live in the engine (stok/asset/material_source.hpp). Cooker side only, like the other importers.

// Reads the file at `sourcePath` (a virtual path) through `vfs` and parses it.
bool importMaterial(const Vfs &vfs, std::string_view sourcePath, MaterialData *out, std::string *error);

} // namespace stok
