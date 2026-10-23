#include "stok/core/image.hpp"

#include "stok/core/profile.hpp"

#include <algorithm>
#include <cstdlib>
#include <format>
#include <fstream>
#include <iterator>

#pragma warning(push, 0) // third-party headers: not built with our /W4 /WX
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_ONLY_PNG
#include <stb_image.h>
#include <stb_image_write.h>
#pragma warning(pop)

namespace stok {

namespace {

namespace fs = std::filesystem;

void appendBytes(void *context, void *data, int size) {
    auto *bytes = static_cast<std::vector<uint8_t> *>(context);
    const auto *begin = static_cast<const uint8_t *>(data);
    bytes->insert(bytes->end(), begin, begin + size);
}

bool fail(std::string *error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
    return false;
}

} // namespace

bool writePng(const fs::path &path, const ImageRgba8 &image, std::string *error) {
    STOK_PROFILE_ZONE("writePng");
    if (!image.valid()) {
        return fail(error, std::format("cannot write '{}': the image is empty or its pixel data has the wrong size", path.string()));
    }
    std::vector<uint8_t> encoded;
    if (stbi_write_png_to_func(appendBytes, &encoded, static_cast<int>(image.width), static_cast<int>(image.height), 4,
                               image.pixels.data(), static_cast<int>(image.width) * 4) == 0) {
        return fail(error, std::format("cannot encode '{}' as PNG", path.string()));
    }
    std::error_code code;
    if (path.has_parent_path()) {
        fs::create_directories(path.parent_path(), code);
    }
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char *>(encoded.data()), static_cast<std::streamsize>(encoded.size()));
    file.close();
    if (!file) {
        return fail(error, std::format("cannot write '{}'", path.string()));
    }
    return true;
}

std::optional<ImageRgba8> decodePng(const std::vector<uint8_t> &bytes, std::string *error) {
    STOK_PROFILE_ZONE("decodePng");
    int width = 0;
    int height = 0;
    int channels = 0;
    uint8_t *decoded = stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()), &width, &height, &channels, 4);
    if (decoded == nullptr) {
        fail(error, std::format("not a readable PNG ({})", stbi_failure_reason()));
        return std::nullopt;
    }
    ImageRgba8 image;
    image.width = static_cast<uint32_t>(width);
    image.height = static_cast<uint32_t>(height);
    image.pixels.assign(decoded, decoded + static_cast<size_t>(width) * height * 4);
    stbi_image_free(decoded);
    return image;
}

std::optional<ImageRgba8> readPng(const fs::path &path, std::string *error) {
    STOK_PROFILE_ZONE("readPng");
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        fail(error, std::format("cannot open '{}'", path.string()));
        return std::nullopt;
    }
    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    std::string reason;
    std::optional<ImageRgba8> image = decodePng(bytes, &reason);
    if (!image) {
        fail(error, std::format("'{}': {}", path.string(), reason));
    }
    return image;
}

ImageCompareResult compareImages(const ImageRgba8 &actual, const ImageRgba8 &expected, const ImageCompareOptions &options) {
    STOK_PROFILE_ZONE("compareImages");
    ImageCompareResult result;
    result.sameSize = actual.valid() && expected.valid() && actual.width == expected.width && actual.height == expected.height;
    if (!result.sameSize) {
        return result;
    }
    result.pixels = static_cast<uint64_t>(actual.width) * actual.height;
    uint64_t errorSum = 0;
    for (uint64_t i = 0; i < result.pixels; ++i) {
        int worst = 0;
        for (uint64_t channel = 0; channel < 4; ++channel) {
            const int difference = std::abs(int{actual.pixels[i * 4 + channel]} - int{expected.pixels[i * 4 + channel]});
            worst = std::max(worst, difference);
            errorSum += static_cast<uint64_t>(difference);
        }
        result.maxChannelDifference = std::max(result.maxChannelDifference, worst);
        if (worst > options.channelTolerance) {
            ++result.differentPixels;
        }
    }
    result.meanAbsoluteError = static_cast<double>(errorSum) / static_cast<double>(result.pixels * 4);
    result.match = static_cast<double>(result.differentPixels) <= options.maxDifferentFraction * static_cast<double>(result.pixels);
    return result;
}

ImageRgba8 makeDiffImage(const ImageRgba8 &actual, const ImageRgba8 &expected, int channelTolerance) {
    ImageRgba8 diff;
    if (!actual.valid() || !expected.valid() || actual.width != expected.width || actual.height != expected.height) {
        return diff;
    }
    diff.width = actual.width;
    diff.height = actual.height;
    diff.pixels.resize(actual.pixels.size());
    for (size_t i = 0; i < actual.pixels.size(); i += 4) {
        int worst = 0;
        for (size_t channel = 0; channel < 4; ++channel) {
            worst = std::max(worst, std::abs(int{actual.pixels[i + channel]} - int{expected.pixels[i + channel]}));
        }
        if (worst > channelTolerance) {
            diff.pixels[i + 0] = 255;
            diff.pixels[i + 1] = 0;
            diff.pixels[i + 2] = 0;
        } else {
            for (size_t channel = 0; channel < 3; ++channel) {
                diff.pixels[i + channel] = static_cast<uint8_t>(expected.pixels[i + channel] / 4);
            }
        }
        diff.pixels[i + 3] = 255;
    }
    return diff;
}

} // namespace stok
