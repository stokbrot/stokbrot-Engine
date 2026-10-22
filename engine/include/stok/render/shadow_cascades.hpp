#pragma once

#include "stok/core/export.hpp"

#include <cstdint>
#include <string>

// Cascaded shadow maps for a directional light (Task 5.5, decision 034): the CPU side. The camera's view frustum is cut at
// MAX_SHADOW_CASCADES - 1 distances (a mix of linear and logarithmic spacing), each slice gets an orthographic light camera that fits the
// bounding SPHERE of the slice, and the sphere's centre is snapped to the shadow map's texel grid. A sphere does not change size when the camera
// turns, and the snap makes a camera move shift the shadow map by whole texels only, so the edge of a shadow does not crawl (shimmer).
//
// Conventions: matrices are column-major (GLM) like everywhere; the shadow clip space is Vulkan's (x, y in -1..1, uv = xy * 0.5 + 0.5) but the
// depth is NOT reversed: 0 is the light side of the cascade's box, 1 the far side, the map is cleared to 1 and the test is LESS (a point
// is lit when its depth <= the stored depth). Pure maths, no Vulkan: unit-tested in tests/render/shadow_cascade_tests.cpp.

namespace stok {

inline constexpr uint32_t MAX_SHADOW_CASCADES = 4;

struct ShadowCascadeInput {
    float viewProjection[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}; // the camera: world -> clip (perspective, reversed-Z)
    float cameraPosition[3] = {0, 0, 0};
    float lightDirection[3] = {0, -1, 0}; // the way the light travels
    uint32_t mapSize = 2048;              // texels per side of one cascade
    uint32_t cascadeCount = MAX_SHADOW_CASCADES;
    float distance = 100.0f;              // the shadows end this far from the camera (along its forward axis); clamped to the camera's far plane
    float splitLambda = 0.85f;            // 0 = equal slices, 1 = logarithmic
    bool stabilize = true;                // snap the cascade boxes to the texel grid (turning it off shows the shimmer)
    float casterMargin = 100.0f;          // metres in front of a slice (towards the light) that still cast into it
};

struct ShadowCascades {
    uint32_t count = 0;
    float viewProjection[MAX_SHADOW_CASCADES][16] = {}; // world -> shadow clip, per cascade
    float splitFar[MAX_SHADOW_CASCADES] = {};           // camera depth (metres along its forward axis) where cascade i ends
    float texelWorld[MAX_SHADOW_CASCADES] = {};         // world size of one shadow texel
    float depthRange[MAX_SHADOW_CASCADES] = {};         // metres between depth 0 and depth 1
    float cameraForward[3] = {0, 0, -1};
    float nearDepth = 0.0f;                             // camera depth of the near plane
};

// False and a message for a camera matrix that cannot be inverted or is not a perspective one, a zero light direction, a map size or count
// out of range, or a distance below the near plane.
STOK_API bool computeShadowCascades(const ShadowCascadeInput &input, ShadowCascades *out, std::string *error);

} // namespace stok
