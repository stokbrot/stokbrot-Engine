#pragma once

#include "stok/core/export.hpp"
#include "stok/render/renderer.hpp"

// Hand-made geometry and a fixed camera for the golden images of Tasks 2.7 and 2.8, until real scenes exist. Nothing here
// is part of the renderer's job; it only gives tests and the player something to draw.

namespace stok {

// A cube centred on the origin with 6 flat-coloured faces (24 vertices, 36 indices), counter-clockwise seen from outside.
// Face colours (linear): +X red, -X cyan, +Y green, -Y magenta, +Z blue, -Z yellow.
STOK_API MeshData makeColorCube(float halfSize = 0.5f);

// A fixed orthographic "isometric" view for the test cube: looks at the origin from above, in front and to the right, so
// the +Y, +Z and +X faces are visible. Column-major, maps to Vulkan clip space (y down, depth 0..1); `aspect` = width / height.
STOK_API void makeTestCubeViewProjection(float aspect, float out[16]);

} // namespace stok
