#include "stok/core/image.hpp"

#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <string>

namespace {

using namespace stok;
namespace fs = std::filesystem;

ImageRgba8 gradient(uint32_t width, uint32_t height) {
    ImageRgba8 image;
    image.width = width;
    image.height = height;
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            image.pixels.insert(image.pixels.end(), {static_cast<uint8_t>(x * 7), static_cast<uint8_t>(y * 11),
                                                     static_cast<uint8_t>(x + y), static_cast<uint8_t>(255 - x)});
        }
    }
    return image;
}

struct TempDir {
    // one folder per test process: ctest runs the cases in parallel and a shared folder made remove_all fail with "Access is denied"
    fs::path path = fs::temp_directory_path() /
                    ("stok_image_tests_" + std::to_string(fs::file_time_type::clock::now().time_since_epoch().count()));
    TempDir() {
        fs::remove_all(path);
        fs::create_directories(path);
    }
    ~TempDir() { fs::remove_all(path); }
};

} // namespace

TEST_CASE("Image: a PNG round trip keeps every pixel including alpha") {
    TempDir dir;
    const ImageRgba8 original = gradient(37, 19); // an odd size: no row padding assumptions
    std::string error;
    REQUIRE_MESSAGE(writePng(dir.path / "sub" / "a.png", original, &error), error); // missing folders are created
    const auto loaded = readPng(dir.path / "sub" / "a.png", &error);
    REQUIRE_MESSAGE(loaded.has_value(), error);
    CHECK(loaded->width == 37);
    CHECK(loaded->height == 19);
    CHECK(loaded->pixels == original.pixels);
}

TEST_CASE("Image: bad input gives a readable error") {
    TempDir dir;
    std::string error;
    CHECK_FALSE(readPng(dir.path / "missing.png", &error).has_value());
    CHECK(error.find("missing.png") != std::string::npos);

    std::ofstream(dir.path / "not.png") << "this is not a PNG";
    error.clear();
    CHECK_FALSE(readPng(dir.path / "not.png", &error).has_value());
    CHECK(error.find("not a readable PNG") != std::string::npos);

    error.clear();
    CHECK_FALSE(writePng(dir.path / "empty.png", ImageRgba8{}, &error));
    CHECK_FALSE(error.empty());
    CHECK_FALSE(fs::exists(dir.path / "empty.png"));
}

TEST_CASE("Image: compare counts pixels beyond the tolerance") {
    const ImageRgba8 expected = gradient(10, 10);
    ImageRgba8 actual = expected;

    ImageCompareResult same = compareImages(actual, expected, {});
    CHECK(same.match);
    CHECK(same.differentPixels == 0);
    CHECK(same.maxChannelDifference == 0);
    CHECK(same.meanAbsoluteError == 0.0);

    actual.pixels[0] = static_cast<uint8_t>(actual.pixels[0] + 3);       // pixel 0, red off by 3
    actual.pixels[4 * 5 + 3] = static_cast<uint8_t>(actual.pixels[4 * 5 + 3] - 10); // pixel 5, alpha off by 10
    const ImageCompareResult strict = compareImages(actual, expected, {});
    CHECK_FALSE(strict.match);
    CHECK(strict.differentPixels == 2);
    CHECK(strict.maxChannelDifference == 10);
    CHECK(strict.meanAbsoluteError == doctest::Approx(13.0 / 400.0));

    CHECK(compareImages(actual, expected, {.channelTolerance = 3}).differentPixels == 1); // only the alpha one is beyond 3
    CHECK(compareImages(actual, expected, {.channelTolerance = 10}).match);
    CHECK(compareImages(actual, expected, {.channelTolerance = 0, .maxDifferentFraction = 0.02}).match);  // 2 of 100
    CHECK_FALSE(compareImages(actual, expected, {.channelTolerance = 0, .maxDifferentFraction = 0.019}).match);
}

TEST_CASE("Image: different sizes never match") {
    const ImageCompareResult result = compareImages(gradient(4, 4), gradient(4, 5), {.channelTolerance = 255, .maxDifferentFraction = 1.0});
    CHECK_FALSE(result.sameSize);
    CHECK_FALSE(result.match);
    CHECK_FALSE(makeDiffImage(gradient(4, 4), gradient(4, 5), 0).valid());
}

TEST_CASE("Image: the diff image marks differing pixels red") {
    const ImageRgba8 expected = gradient(6, 3);
    ImageRgba8 actual = expected;
    actual.pixels[4 * 7 + 1] = static_cast<uint8_t>(actual.pixels[4 * 7 + 1] + 40); // pixel 7 = (1, 1)
    const ImageRgba8 diff = makeDiffImage(actual, expected, 0);
    REQUIRE(diff.valid());
    CHECK(diff.pixel(1, 1)[0] == 255);
    CHECK(diff.pixel(1, 1)[1] == 0);
    CHECK(diff.pixel(1, 1)[2] == 0);
    CHECK(diff.pixel(1, 1)[3] == 255);
    CHECK(diff.pixel(2, 1)[0] == expected.pixel(2, 1)[0] / 4); // untouched pixels: darkened expected image
    CHECK(makeDiffImage(actual, expected, 40).pixel(1, 1)[0] == expected.pixel(1, 1)[0] / 4); // within tolerance: not red
}
