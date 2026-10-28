#pragma once

#include "stok/core/export.hpp"

#include <glm/glm.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// Color grading (Task 13.2a, decision 125): applied by the post chain after the tonemapper, on the display-linear picture.
// Order: white balance (temperature, tint) -> gain, lift, gamma -> contrast (around 0.18) -> saturation -> 3D LUT (looked up in
// sRGB-encoded space, like the LUTs of grading tools). All defaults are the identity; `enabled = false` skips the whole step
// (the picture is then bit-identical to the ungraded one).

namespace stok {

inline constexpr uint32_t GRADING_LUT_SIZE = 32; // every LUT is resampled to 32^3

// size^3 RGB triples, red varying fastest, then green, then blue (the order of a .cube file)
struct GradingLut {
    uint32_t size = GRADING_LUT_SIZE;
    std::vector<float> rgb;
};

STOK_API std::shared_ptr<const GradingLut> identityGradingLut();
// Parses an Adobe/Resolve .cube file (LUT_3D_SIZE, DOMAIN_MIN/MAX, comments, TITLE). 1D LUTs and malformed files are refused with a
// message naming the line. The result is resampled to GRADING_LUT_SIZE (trilinear) when the file has another size.
STOK_API bool parseCubeLut(std::string_view text, GradingLut *out, std::string *error);

struct ColorGrading {
    bool enabled = false;
    float temperature = 0.0f; // -1 cooler .. 1 warmer
    float tint = 0.0f;        // -1 green .. 1 magenta
    glm::vec3 lift{0.0f};     // added to the shadows
    glm::vec3 gamma{1.0f};    // midtones (> 1 brightens)
    glm::vec3 gain{1.0f};     // multiplies the highlights
    float contrast = 1.0f;
    float saturation = 1.0f;
    std::shared_ptr<const GradingLut> lut; // null = none
    float lutStrength = 1.0f;              // 0 = the LUT has no effect, 1 = full
};

// The grading at t = 0 (a) .. 1 (b). A disabled side counts as the identity, so a volume can fade a grade in. The LUT fades with
// lutStrength (a missing LUT is an identity LUT).
STOK_API ColorGrading blendGrading(const ColorGrading &a, const ColorGrading &b, float t);
// Weight 0..1 of a box volume at a point: the box is the unit cube [-0.5, 0.5]^3 of `model` (column-major), the weight falls from 1
// to 0 over `blendDistance` metres inside its faces (0 = a hard edge). Outside the box it is 0.
STOK_API float boxVolumeWeight(const float model[16], float blendDistance, const glm::vec3 &point);
// The same step as shaders/post.slang for one display-linear color (for tests).
STOK_API glm::vec3 gradeColor(const ColorGrading &grading, glm::vec3 color);

} // namespace stok
