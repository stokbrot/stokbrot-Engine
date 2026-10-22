#pragma once

#include <cstddef>
#include <cstdint>

namespace stok {

// The engine's mesh vertex, defined once. The cooker writes it, the runtime reads it from cooked models and (Task 3.3b)
// the renderer pulls it from a storage buffer. All float32, 48 bytes, no padding. Quantization comes later and will
// bump the cooked model's type version.
//   position  object space, metres
//   normal    unit length; generated (area-weighted) when the source has none
//   uv        glTF convention (origin top left), 0 when the source has none
//   tangent   xyz + handedness w; from the source, or (Task 5.2) generated from the UVs by the importer (submesh flags say which);
//             all zero when there are neither tangents nor UVs
struct ModelVertex {
    float position[3];
    float normal[3];
    float uv[2];
    float tangent[4];
};
static_assert(sizeof(ModelVertex) == 48, "ModelVertex is part of the cooked model format");
static_assert(offsetof(ModelVertex, normal) == 12 && offsetof(ModelVertex, uv) == 24 && offsetof(ModelVertex, tangent) == 32,
              "ModelVertex is part of the cooked model format");

} // namespace stok
