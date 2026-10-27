#pragma once

#include "stok/core/guid.hpp"

#include <array>
#include <filesystem>
#include <string>

namespace stok::editor {

// The editor's built-in shapes (Task 13.4, decision 109): Entity > Cube and Entity > Plane. A
// MeshRenderer needs a cooked model, so the first time a shape is added the editor writes a small
// glTF Binary file and its .meta (with a FIXED guid, the same in every project) into
// <project>/assets/primitives/. The background cook then turns them into models like any other
// asset, and every entity made from the shape keeps working across projects and sessions. The
// material is a neutral grey (base colour 0.8, roughness 0.8), so a new cube looks like a cube and
// not like the magenta missing-model checker.
//
//   ensurePrimitiveAssets(project->rootDirectory(), PrimitiveKind::Cube, &error);   // writes the
//   two files if they are not there yet editing.createPrimitive("Cube",
//   primitiveGuid(PrimitiveKind::Cube));
enum class PrimitiveKind { Cube, Sphere, Plane };

constexpr std::array<PrimitiveKind, 3> ALL_PRIMITIVES = {PrimitiveKind::Cube, PrimitiveKind::Sphere, PrimitiveKind::Plane};

const char *primitiveName(PrimitiveKind kind); // "Cube", "Sphere", "Plane"
Guid primitiveGuid(PrimitiveKind kind);
// The folder below the project root and the file name: "assets/primitives/cube.glb".
std::string primitiveSourcePath(PrimitiveKind kind);

// The bytes of the .glb (a unit cube centred on the origin with 24 vertices, or a 1 x 1 plane
// facing +Y) and of the .meta file.
std::string buildPrimitiveGlb(PrimitiveKind kind);
std::string buildPrimitiveMeta(PrimitiveKind kind);

// Writes the .glb and .meta below `projectRoot` unless they exist; with std::filesystem, because
// the mounted project folder may be read-only. True if the files are there afterwards; false and a
// message otherwise. `*written` tells whether it wrote them now (the cook then has work).
bool ensurePrimitiveAssets(const std::filesystem::path &projectRoot, PrimitiveKind kind,
                           std::string *error, bool *written = nullptr);

} // namespace stok::editor
