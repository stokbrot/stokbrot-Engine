#pragma once

#include "stok/core/export.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

// 8-bit RGBA images in memory, PNG files, and the comparison golden-image tests are built on (tests/golden/).
// Real file system paths only: callers resolve virtual paths (user://...) first.

namespace stok {

struct ImageRgba8 {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> pixels; // width * height * 4 bytes, tightly packed, row 0 is the top row

    bool valid() const { return width > 0 && height > 0 && pixels.size() == static_cast<size_t>(width) * height * 4; }
    const uint8_t *pixel(uint32_t x, uint32_t y) const { return pixels.data() + (static_cast<size_t>(y) * width + x) * 4; }
};

// Writes a PNG (creating missing parent folders). False and a readable message on failure.
STOK_API bool writePng(const std::filesystem::path &path, const ImageRgba8 &image, std::string *error);
// Reads any PNG as RGBA (a PNG without alpha gets 255). nullopt and a message on failure.
STOK_API std::optional<ImageRgba8> readPng(const std::filesystem::path &path, std::string *error);

// The same from PNG bytes already in memory (a file read through the Vfs, Task 9.5).
STOK_API std::optional<ImageRgba8> decodePng(const std::vector<uint8_t> &bytes, std::string *error);

struct ImageCompareOptions {
    int channelTolerance = 0;          // a pixel differs if any channel is off by more than this (0..255)
    double maxDifferentFraction = 0.0; // the images match if at most this fraction of pixels differ (0..1)
};

struct ImageCompareResult {
    bool sameSize = false;
    uint64_t pixels = 0;          // compared pixels (0 when the sizes differ)
    uint64_t differentPixels = 0; // pixels with a channel beyond the tolerance
    int maxChannelDifference = 0; // largest single-channel difference over all pixels
    double meanAbsoluteError = 0; // mean over all channels, in 0..255 units
    bool match = false;           // same size and differentPixels <= maxDifferentFraction * pixels
};
STOK_API ImageCompareResult compareImages(const ImageRgba8 &actual, const ImageRgba8 &expected, const ImageCompareOptions &options);

// A picture of where two same-size images differ: matching pixels are the expected image darkened to a quarter,
// differing ones are solid red. Empty (invalid) when the sizes differ.
STOK_API ImageRgba8 makeDiffImage(const ImageRgba8 &actual, const ImageRgba8 &expected, int channelTolerance);

} // namespace stok
