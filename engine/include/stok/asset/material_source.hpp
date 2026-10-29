#pragma once

#include "stok/asset/material_asset.hpp"
#include "stok/core/export.hpp"

#include <string>
#include <string_view>

namespace stok {

// The `.mat` source format (JSON) of a material: the cooker imports it and the editor's material panel reads and writes it (Task 13.7).
//
//   {
//     "shader": "mesh",                         optional, 1..31 characters
//     "baseColorFactor": [1, 1, 1, 1],          optional, linear RGBA
//     "emissiveFactor": [0, 0, 0],              optional
//     "metallicFactor": 1, "roughnessFactor": 1, optional
//     "alphaMode": "opaque" | "mask" | "blend", optional, default opaque
//     "alphaCutoff": 0.5,                       optional, 0..1
//     "doubleSided": false,                     optional
//     "textures": { "baseColor": "<guid>", "normal": "<guid>", "metallicRoughness": "<guid>", "occlusion": "<guid>",
//                   "emissive": "<guid>" }      optional, each a texture asset's GUID (32 hex digits)
//   }
//
// Unknown keys and wrong types are errors with the key named. The texture GUIDs are not checked against a database here.
STOK_API bool parseMaterialJson(std::string_view json, MaterialData *out, std::string *error);

// The canonical `.mat` text of a material (every key, sorted, 2-space indent): parseMaterialJson(materialToJson(m)) == m.
STOK_API std::string materialToJson(const MaterialData &material);

} // namespace stok
