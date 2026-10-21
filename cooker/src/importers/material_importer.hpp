#pragma once

#include "stok/asset/material_asset.hpp"

#include <string>
#include <string_view>

namespace stok {

class Vfs;

// The `.mat` importer: a JSON file (written by hand or a tool) becomes MaterialData. Cooker side only, like the other importers.
//
//   {
//     "shader": "mesh",                         optional, 1..31 characters
//     "baseColorFactor": [1, 1, 1, 1],          optional, linear RGBA
//     "emissiveFactor": [0, 0, 0],              optional
//     "metallicFactor": 1, "roughnessFactor": 1, optional (stored for Phase 5)
//     "alphaMode": "opaque" | "mask" | "blend", optional, default opaque
//     "alphaCutoff": 0.5,                       optional, 0..1
//     "doubleSided": false,                     optional
//     "textures": { "baseColor": "<guid>", "normal": "<guid>", "metallicRoughness": "<guid>", "occlusion": "<guid>",
//                   "emissive": "<guid>" }      optional, each a texture asset's GUID (32 hex digits)
//   }
//
// Unknown keys and wrong types are errors with the key named. The texture GUIDs are not checked against a database here.
bool parseMaterialJson(std::string_view json, MaterialData *out, std::string *error);

// The canonical `.mat` text of a material (every key, sorted, 2-space indent): parseMaterialJson(materialToJson(m)) == m.
std::string materialToJson(const MaterialData &material);

// Reads the file at `sourcePath` (a virtual path) through `vfs` and parses it.
bool importMaterial(const Vfs &vfs, std::string_view sourcePath, MaterialData *out, std::string *error);

} // namespace stok
