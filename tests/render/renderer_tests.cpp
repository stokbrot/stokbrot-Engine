// The renderer facade on the real GPU: clear colours must read back as the exact 8-bit sRGB values, and the validation
// layer must stay quiet (including synchronization between frames that reuse the target and the readback buffer).
#include "stok/core/cvar.hpp"
#include "stok/core/frame_stats.hpp"
#include "stok/gpu/gpu_device.hpp"
#include "stok/render/renderer.hpp"

#include <doctest/doctest.h>

#include <cmath>
#include <memory>
#include <string>

namespace {

using namespace stok;

std::unique_ptr<GpuDevice> makeDevice() {
    std::string error;
    auto device = GpuDevice::create({}, &error);
    REQUIRE_MESSAGE(device != nullptr, error);
    return device;
}

struct CleanRun {
    GpuValidationCounts validation = gpuValidationCounts();
    int64_t leaks = gpuLeakedResources();
    ~CleanRun() {
        const GpuValidationCounts now = gpuValidationCounts();
        CHECK(now.errors == validation.errors);
        CHECK(now.warnings == validation.warnings);
        CHECK(gpuLeakedResources() == leaks);
    }
};

// The sRGB transfer function (IEC 61966-2-1), as 8 bits: what a linear value must read back as from an sRGB target.
int encodeSrgb(float linear) {
    const double c = linear;
    const double encoded = c <= 0.0031308 ? 12.92 * c : 1.055 * std::pow(c, 1.0 / 2.4) - 0.055;
    return static_cast<int>(std::lround(encoded * 255.0));
}

// Every pixel must be `expected` (RGB exact within `slack` of the rounding the GPU may choose; alpha is not encoded).
void checkUniform(const ImageRgba8 &picture, const int expected[4], int slack) {
    REQUIRE(picture.valid());
    int worst = 0;
    for (uint32_t y = 0; y < picture.height; ++y) {
        for (uint32_t x = 0; x < picture.width; ++x) {
            for (int channel = 0; channel < 4; ++channel) {
                worst = std::max(worst, std::abs(int{picture.pixel(x, y)[channel]} - expected[channel]));
            }
        }
    }
    CHECK_MESSAGE(worst <= slack, "largest channel error " << worst << " (expected " << expected[0] << "," << expected[1] << ","
                                                           << expected[2] << "," << expected[3] << ", first pixel "
                                                           << int{picture.pixel(0, 0)[0]} << "," << int{picture.pixel(0, 0)[1]} << ","
                                                           << int{picture.pixel(0, 0)[2]} << "," << int{picture.pixel(0, 0)[3]} << ")");
}

std::unique_ptr<Renderer> makeRenderer(GpuDevice &device, uint32_t width, uint32_t height) {
    std::string error;
    auto renderer = Renderer::create(device, {.width = width, .height = height}, &error);
    REQUIRE_MESSAGE(renderer != nullptr, error);
    return renderer;
}

} // namespace

TEST_CASE("Renderer: the clear colour reads back as exact 8-bit values") {
    CleanRun clean;
    auto device = makeDevice();
    auto renderer = makeRenderer(*device, 61, 37); // odd size on purpose: the copy must not assume padded rows

    struct Case {
        RenderView view;
        int expected[4];
    };
    const Case cases[] = {
        {{{0.0f, 0.0f, 0.0f, 1.0f}}, {0, 0, 0, 255}},
        {{{1.0f, 1.0f, 1.0f, 1.0f}}, {255, 255, 255, 255}},
        {{{1.0f, 0.0f, 0.0f, 1.0f}}, {255, 0, 0, 255}},
        {{{0.0f, 1.0f, 0.0f, 0.0f}}, {0, 255, 0, 0}},
        {{{0.0f, 0.0f, 1.0f, 1.0f}}, {0, 0, 255, 255}},
        {{{0.5f, 0.25f, 0.0f, 1.0f}}, {encodeSrgb(0.5f), encodeSrgb(0.25f), 0, 255}}, // 188, 137: the target is sRGB
        {{{0.2f, 0.4f, 0.8f, 0.5f}}, {encodeSrgb(0.2f), encodeSrgb(0.4f), encodeSrgb(0.8f), 128}},
    };
    CHECK(cases[5].expected[0] == 188);
    CHECK(cases[5].expected[1] == 137);
    for (const Case &c : cases) {
        renderer->renderFrame(c.view, true);
        ImageRgba8 picture;
        std::string error;
        REQUIRE_MESSAGE(renderer->readLastCapture(&picture, &error), error);
        CHECK(picture.width == 61);
        CHECK(picture.height == 37);
        // sRGB encoding is done in hardware: allow one step of rounding difference between vendors; alpha is linear
        checkUniform(picture, c.expected, 1);
    }
    CHECK(renderer->framesRendered() == 7);
    CHECK(renderer->capturesTaken() == 7);
}

TEST_CASE("Renderer: the full-intensity and zero values are exact, not just close") {
    CleanRun clean;
    auto device = makeDevice();
    auto renderer = makeRenderer(*device, 16, 16);
    renderer->renderFrame({{1.0f, 0.0f, 1.0f, 1.0f}}, true);
    ImageRgba8 picture;
    std::string error;
    REQUIRE_MESSAGE(renderer->readLastCapture(&picture, &error), error);
    const int expected[4] = {255, 0, 255, 255};
    checkUniform(picture, expected, 0);
}

TEST_CASE("Renderer: many frames in a row, only some captured, always the colour of the last captured one") {
    CleanRun clean;
    auto device = makeDevice();
    auto renderer = makeRenderer(*device, 32, 32);
    for (int i = 0; i < 40; ++i) {
        const bool capture = i % 5 == 4;
        const float level = static_cast<float>(i) / 40.0f;
        renderer->renderFrame({{level, 0.0f, 0.0f, 1.0f}}, capture);
        if (capture) {
            ImageRgba8 picture;
            std::string error;
            REQUIRE_MESSAGE(renderer->readLastCapture(&picture, &error), error);
            const int expected[4] = {encodeSrgb(level), 0, 0, 255};
            checkUniform(picture, expected, 1);
        }
    }
    CHECK(renderer->framesRendered() == 40);
    CHECK(device->framesSubmitted() == 40);
}

TEST_CASE("Renderer: reading back without a captured frame is an error, a bad size is refused") {
    CleanRun clean;
    auto device = makeDevice();
    auto renderer = makeRenderer(*device, 8, 8);
    renderer->renderFrame({}, false);
    ImageRgba8 picture;
    std::string error;
    CHECK_FALSE(renderer->readLastCapture(&picture, &error));
    CHECK(error.find("captureForReadback") != std::string::npos);

    error.clear();
    CHECK(Renderer::create(*device, {.width = 0, .height = 8}, &error) == nullptr);
    CHECK(error.find("0x8") != std::string::npos);
    error.clear();
    CHECK(Renderer::create(*device, {.width = 8, .height = 1u << 30}, &error) == nullptr);
    CHECK_FALSE(error.empty());
    CHECK(device->memoryStats().liveImages == 3); // colour and depth of the first renderer: the failed creates left nothing behind
}

TEST_CASE("Renderer: stats and GPU memory tags show the target, the depth buffer and the readback buffer") {
    CleanRun clean;
    auto device = makeDevice();
    {
        auto renderer = makeRenderer(*device, 64, 32);
        renderer->renderFrame({}, true);
        ImageRgba8 picture;
        std::string error;
        REQUIRE_MESSAGE(renderer->readLastCapture(&picture, &error), error);

        FrameStats stats;
        renderer->reportStats(stats);
        device->reportStats(stats);
        const GpuDevice::MemoryStats memory = device->memoryStats();
        CHECK(memory.count[static_cast<int>(GpuMemoryTag::RenderTarget)] == 3); // 8-bit target, depth buffer and HDR scene target
        CHECK(memory.count[static_cast<int>(GpuMemoryTag::Readback)] == 2); // 8-bit and HDR readback buffers
        CHECK(memory.bytes[static_cast<int>(GpuMemoryTag::Readback)] >= 64 * 32 * (4 + 8));
    }
    const GpuDevice::MemoryStats after = device->memoryStats();
    CHECK(after.liveImages == 0); // the renderer's destructor frees both
    CHECK(after.liveBuffers == 0);
}

TEST_CASE("Renderer: the clear colour cvar text is parsed strictly") {
    float color[4] = {};
    std::string error;
    CHECK(parseClearColor("0.5 0.25 0", color, &error));
    CHECK(color[0] == 0.5f);
    CHECK(color[1] == 0.25f);
    CHECK(color[2] == 0.0f);
    CHECK(color[3] == 1.0f); // alpha defaults to opaque
    CHECK(parseClearColor("0 0 0 0.5", color, &error));
    CHECK(color[3] == 0.5f);
    CHECK_FALSE(parseClearColor("0.5 0.5", color, &error));
    CHECK_FALSE(parseClearColor("0.5 0.5 0.5 0.5 0.5", color, &error));
    CHECK_FALSE(parseClearColor("1.5 0 0", color, &error));
    CHECK_FALSE(parseClearColor("red 0 0", color, &error));
    CHECK_FALSE(parseClearColor("0.5x 0 0", color, &error));
    CHECK_FALSE(parseClearColor("nan 0 0", color, &error));
}
