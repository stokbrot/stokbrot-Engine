// Compute, array and cube images, per-mip and per-layer views, storage images, the comparison sampler, depth bias and the extra formats
// (Task 5.4a) on the real GPU. The workloads are in engine/src/gpu/gpu_probe.cpp and shaders/probe.slang; each test checks that the
// validation layer stayed quiet and nothing leaked.
#include "stok/gpu/gpu_device.hpp"
#include "stok/gpu/gpu_probe.hpp"

#include <doctest/doctest.h>

#include <cmath>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace stok;

struct CleanRun {
    GpuValidationCounts validation = gpuValidationCounts();
    int64_t leaks = gpuLeakedResources();
    ~CleanRun() {
        const GpuValidationCounts now = gpuValidationCounts();
        CHECK_MESSAGE(now.errors == validation.errors, "validation errors during the test");
        CHECK_MESSAGE(now.warnings == validation.warnings, "validation warnings during the test");
        CHECK(gpuLeakedResources() == leaks);
    }
};

std::unique_ptr<GpuDevice> makeDevice() {
    std::string error;
    auto device = GpuDevice::create({}, &error);
    REQUIRE_MESSAGE(device != nullptr, error);
    return device;
}

std::vector<uint8_t> probeShader() {
    std::ifstream in(std::string(STOK_TEST_ENGINE_ASSETS) + "/shaders/probe.spv", std::ios::binary);
    REQUIRE_MESSAGE(in.good(), "shaders/probe.spv is missing (build the stok_shaders target)");
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

} // namespace

TEST_CASE("GpuCompute: a compute shader fills a storage buffer and the CPU reads every value back exactly") {
    CleanRun clean;
    auto device = makeDevice();
    const std::vector<uint8_t> spirv = probeShader();
    constexpr uint32_t COUNT = 1000; // not a multiple of the 64-thread group: the bounds check in the shader matters
    std::vector<uint32_t> values;
    std::string error;
    REQUIRE_MESSAGE(gpuProbeComputeBuffer(*device, spirv, COUNT, &values, &error), error);
    REQUIRE(values.size() == COUNT);
    uint32_t wrong = 0;
    for (uint32_t i = 0; i < COUNT; ++i) {
        wrong += values[i] != i * 3u + 1u ? 1u : 0u;
    }
    CHECK_MESSAGE(wrong == 0, wrong << " of " << COUNT << " values differ");
}

TEST_CASE("GpuCompute: a compute shader writes a storage image and every texel reads back exactly") {
    CleanRun clean;
    auto device = makeDevice();
    const std::vector<uint8_t> spirv = probeShader();
    constexpr uint32_t SIZE = 20; // not a multiple of the 8x8 group
    std::vector<float> texels;
    std::string error;
    REQUIRE_MESSAGE(gpuProbeComputeImage(*device, spirv, SIZE, &texels, &error), error);
    REQUIRE(texels.size() == SIZE * SIZE);
    uint32_t wrong = 0;
    for (uint32_t y = 0; y < SIZE; ++y) {
        for (uint32_t x = 0; x < SIZE; ++x) {
            wrong += texels[y * SIZE + x] != static_cast<float>(x + 100 * y) ? 1u : 0u;
        }
    }
    CHECK_MESSAGE(wrong == 0, wrong << " of " << SIZE * SIZE << " texels differ");
}

TEST_CASE("GpuCompute: a cube image written per face and per mip is sampled through a cube view") {
    CleanRun clean;
    auto device = makeDevice();
    const std::vector<uint8_t> spirv = probeShader();
    GpuProbeCubeResult result;
    std::string error;
    REQUIRE_MESSAGE(gpuProbeCube(*device, spirv, &result, &error), error);
    for (int face = 0; face < 6; ++face) {
        // direction -> face is Vulkan's order +X -X +Y -Y +Z -Z; the shader wrote (value, face + 1, x, y) into that layer
        const float *mip0 = result.mip0[face];
        const float *mip1 = result.mip1[face];
        CHECK_MESSAGE(mip0[0] == doctest::Approx(10.0f + static_cast<float>(face)), "mip 0 value of face " << face);
        CHECK_MESSAGE(mip0[1] == doctest::Approx(static_cast<float>(face + 1)), "mip 0 face id of face " << face);
        CHECK_MESSAGE(mip0[2] == doctest::Approx(3.5f).epsilon(0.01), "mip 0 x of face " << face); // the face centre sits between texels 3 and 4
        CHECK_MESSAGE(mip0[3] == doctest::Approx(3.5f).epsilon(0.01), "mip 0 y of face " << face);
        CHECK_MESSAGE(mip1[0] == doctest::Approx(50.0f + static_cast<float>(face)), "mip 1 value of face " << face);
        CHECK_MESSAGE(mip1[1] == doctest::Approx(static_cast<float>(face + 1)), "mip 1 face id of face " << face);
        CHECK_MESSAGE(mip1[2] == doctest::Approx(1.5f).epsilon(0.01), "mip 1 x of face " << face);
    }
}

TEST_CASE("GpuCompute: depth bias shifts the stored depth by the requested steps and the clamp limits it") {
    CleanRun clean;
    auto device = makeDevice();
    const std::vector<uint8_t> spirv = probeShader();
    constexpr float CONSTANT = 1000.0f;
    constexpr float CLAMP = 1e-5f;
    GpuProbeDepthResult result;
    std::string error;
    REQUIRE_MESSAGE(gpuProbeDepth(*device, spirv, CONSTANT, CLAMP, 0.4f, 0.6f, &result, &error), error);
    CHECK(result.plain == 0.5f);
    // a depth step at 0.5 in D32F is 2^-24 (exponent -1, 23 mantissa bits); the constant factor counts these steps
    const float step = std::ldexp(1.0f, -24);
    const float shift = result.biased - result.plain;
    CHECK_MESSAGE(shift == doctest::Approx(CONSTANT * step).epsilon(0.02), "shift " << shift << " expected " << CONSTANT * step);
    CHECK_MESSAGE(result.biased > result.plain, "a positive bias moves depth towards 1");
    const float clamped = result.clamped - result.plain;
    CHECK_MESSAGE(clamped == doctest::Approx(CLAMP).epsilon(0.02), "clamped shift " << clamped << " expected " << CLAMP);
    CHECK(clamped < shift);
}

TEST_CASE("GpuCompute: a comparison sampler answers 1 or 0 against the stored depth") {
    CleanRun clean;
    auto device = makeDevice();
    const std::vector<uint8_t> spirv = probeShader();
    GpuProbeDepthResult result;
    std::string error;
    REQUIRE_MESSAGE(gpuProbeDepth(*device, spirv, 1.0f, 0.0f, 0.4f, 0.6f, &result, &error), error);
    // the sampler compares GREATER_OR_EQUAL: reference >= stored (0.5)
    CHECK(result.compareLow == 0.0f);
    CHECK(result.compareHigh == 1.0f);
}

TEST_CASE("GpuCompute: array and cube images are created, sized and refused as described") {
    CleanRun clean;
    auto device = makeDevice();
    std::string error;
    GpuImageDesc array;
    array.name = "test.array";
    array.width = array.height = 16;
    array.layers = 4;
    array.mipLevels = 3;
    array.format = GpuFormat::Rg16Float;
    array.usage = GpuImageUsage::Sampled | GpuImageUsage::Storage | GpuImageUsage::TransferDst;
    const GpuImageHandle arrayImage = device->createImage(array, &error);
    CHECK_MESSAGE(!arrayImage.isNull(), error);
    CHECK(device->imageBytes(arrayImage) >= 16u * 16u * 4u * 4u); // at least 4 layers of mip 0

    GpuImageDesc cube = array;
    cube.name = "test.cube";
    cube.layers = 6;
    cube.cube = true;
    const GpuImageHandle cubeImage = device->createImage(cube, &error);
    CHECK_MESSAGE(!cubeImage.isNull(), error);

    GpuImageDesc badCube = cube;
    badCube.name = "test.badcube";
    badCube.layers = 5;
    CHECK(device->createImage(badCube, &error).isNull());
    CHECK(error.find("cube image needs 6 layers") != std::string::npos);
    badCube.layers = 6;
    badCube.height = 8;
    CHECK(device->createImage(badCube, &error).isNull());
    GpuImageDesc noLayers = array;
    noLayers.name = "test.nolayers";
    noLayers.layers = 0;
    CHECK(device->createImage(noLayers, &error).isNull());

    // uploads fill single-layer images only
    std::vector<uint8_t> pixels(16 * 16 * 4);
    CHECK_FALSE(device->uploadToImage(arrayImage, pixels.data(), pixels.size(), false, &error));
    CHECK(error.find("layers") != std::string::npos);

    CHECK(device->destroyImage(arrayImage));
    CHECK(device->destroyImage(cubeImage));
}

TEST_CASE("GpuCompute: every extra format creates an image and reports its texel size") {
    CleanRun clean;
    auto device = makeDevice();
    struct Case {
        GpuFormat format;
        uint32_t bytes;
    };
    const Case cases[] = {{GpuFormat::R8Unorm, 1},    {GpuFormat::R16Float, 2},     {GpuFormat::Rg16Float, 4},   {GpuFormat::R32Float, 4},
                          {GpuFormat::Rg32Float, 8}, {GpuFormat::Rgba32Float, 16}, {GpuFormat::Rg11B10Float, 4}};
    for (const Case &c : cases) {
        CHECK_MESSAGE(gpuFormatBytesPerPixel(c.format) == c.bytes, gpuFormatName(c.format));
        CHECK_MESSAGE(gpuImageLevelBytes(c.format, 4, 4) == 16u * c.bytes, gpuFormatName(c.format));
        GpuImageDesc desc;
        desc.name = std::string("test.") + gpuFormatName(c.format);
        desc.width = desc.height = 8;
        desc.format = c.format;
        desc.usage = GpuImageUsage::Sampled | GpuImageUsage::TransferDst;
        std::string error;
        const GpuImageHandle image = device->createImage(desc, &error);
        CHECK_MESSAGE(!image.isNull(), error);
        CHECK(device->destroyImage(image));
    }
}
