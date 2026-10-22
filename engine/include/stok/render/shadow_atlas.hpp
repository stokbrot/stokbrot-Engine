#pragma once

#include "stok/core/export.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

// Shadows of spot and point lights in one atlas (Task 5.6, decision 035): the CPU side. The atlas is one square D32 image cut into square tiles.
// A spot light takes one tile (a perspective projection that covers its cone), a point light six (the faces of a cube, 90 degrees each, in the
// order +X -X +Y -Y +Z -Z). planShadowAtlas hands the tiles to the lights that matter most on screen and drops the rest; the lit shader picks
// the tile of a point light from the dominant axis of the vector from the light to the surface.
//
// Conventions like the cascades (shadow_cascades.hpp): column-major matrices, Vulkan clip space (uv = xy * 0.5 + 0.5), depth NOT reversed
// (0 near, 1 far, cleared to 1, LESS), but the depth is a perspective one (non-linear), so the bias is applied to the world position in the shader.
// Pure maths, no Vulkan: unit-tested in tests/render/shadow_atlas_tests.cpp.

namespace stok {

inline constexpr uint32_t MAX_ATLAS_TILES = 32;
inline constexpr uint32_t POINT_LIGHT_FACES = 6;
inline constexpr float ATLAS_NEAR_PLANE = 0.05f;
inline constexpr float ATLAS_DEFAULT_RANGE = 100.0f; // far plane of a light with range 0

struct AtlasLightInput {
    bool point = false; // false: spot
    float position[3] = {0, 0, 0};
    float direction[3] = {0, -1, 0}; // spot: the way the light travels
    float range = 10.0f;             // 0 = none (the far plane becomes ATLAS_DEFAULT_RANGE)
    float outerConeDegrees = 30.0f;  // spot
};

struct AtlasPlanInput {
    std::span<const AtlasLightInput> lights; // only the lights that ask for shadows
    float cameraPosition[3] = {0, 0, 0};
    uint32_t tilesPerRow = 4;                // the atlas is tilesPerRow x tilesPerRow tiles
    uint32_t budget = 16;                    // at most this many tiles are used (clamped to tilesPerRow^2 and MAX_ATLAS_TILES)
};

struct AtlasTile {
    float viewProjection[16] = {}; // world -> shadow clip
    uint32_t light = 0;            // index into AtlasPlanInput::lights
    uint32_t face = 0;             // point lights: 0..5, spot: 0
    uint32_t x = 0;                // tile column and row in the atlas
    uint32_t y = 0;
};

struct AtlasLightPlan {
    uint32_t firstTile = 0;
    uint32_t tileCount = 0; // 0 = dropped (no room)
};

struct AtlasPlan {
    std::vector<AtlasTile> tiles;
    std::vector<AtlasLightPlan> lights; // one per input light
    uint32_t dropped = 0;               // lights that got no tiles
};

// The importance of a light on screen: the angular size of its sphere of influence seen from the camera (range / distance). Larger = first.
STOK_API float atlasPriority(const AtlasLightInput &light, const float cameraPosition[3]);

// Gives tiles to the most important lights first (ties keep the input order); a light that does not fit is dropped, a smaller one after it may
// still fit. False and a message for a bad input (no tiles per row, a spot with a zero direction, ...).
STOK_API bool planShadowAtlas(const AtlasPlanInput &input, AtlasPlan *out, std::string *error);

} // namespace stok
