#pragma once

// Task 5.7: a floating point image read from a Radiance .hdr file (RGBE), the usual format of HDRI environment maps (stb in this repo is
// built for PNG only). Used by RenderView::environment as an equirectangular environment.

#include "stok/core/export.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace stok {

struct HdrImage {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<float> rgb; // width * height * 3 linear floats, row 0 at the top
};

// Decodes "#?RADIANCE" / "#?RGBE" files in the standard orientation (-Y height +X width), flat or with the new run-length encoding.
// False and a message in `error` for anything else (truncated data, another orientation, the old run-length encoding, a zero size).
STOK_API bool decodeRadianceHdr(std::span<const uint8_t> bytes, HdrImage *out, std::string *error);

} // namespace stok
