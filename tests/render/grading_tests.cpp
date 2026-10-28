// Task 13.2a (decision 125): color grading - the .cube parser, the CPU maths, volume blending, and the shader against the CPU mirror.
#include "stok/core/image.hpp"
#include "stok/core/vfs.hpp"
#include "stok/gpu/gpu_device.hpp"
#include "stok/render/color_grading.hpp"
#include "stok/render/renderer.hpp"
#include "stok/render/test_scene.hpp"

#include <doctest/doctest.h>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <format>
#include <memory>
#include <string>

namespace {

using namespace stok;
namespace fs = std::filesystem;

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

struct TempDir {
    fs::path path;
    TempDir() {
        static std::atomic<int> counter{0};
        path = fs::temp_directory_path() / ("stok_grading_test_" + std::to_string(counter++) + "_" +
                                            std::to_string(fs::file_time_type::clock::now().time_since_epoch().count()));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

struct Rig {
    TempDir cache;
    Vfs vfs;
    std::unique_ptr<GpuDevice> device;
    std::unique_ptr<Renderer> renderer;
    MeshHandle farMesh;
    MeshDraw farDraw;
    Rig() {
        std::string error;
        REQUIRE_MESSAGE(vfs.mountFolder("engine", STOK_TEST_ENGINE_ASSETS, 0, false, &error), error);
        REQUIRE_MESSAGE(vfs.mountFolder("cache", cache.path, 0, true, &error), error);
        device = GpuDevice::create({}, &error);
        REQUIRE_MESSAGE(device != nullptr, error);
        renderer = Renderer::create(*device, {.width = 32, .height = 32, .vfs = &vfs}, &error);
        REQUIRE_MESSAGE(renderer != nullptr, error);
        farMesh = renderer->createMesh(makeUvSphere(0.5f, 16, 8), "far_sphere", &error);
        REQUIRE_MESSAGE(!farMesh.isNull(), error);
        farDraw.mesh = farMesh;
        farDraw.model[12] = 500.0f; // outside the frustum: only makes the frame "lit"
    }
    glm::ivec3 render(const glm::vec3 &color, const ColorGrading &grading) {
        RenderView view{.clearColor = {color.r, color.g, color.b, 1.0f}};
        view.list.draws = std::span<const MeshDraw>(&farDraw, 1);
        view.post.enabled = true;
        view.post.tonemap = Tonemap::None;
        view.post.bloomStrength = 0.0f;
        view.post.grading = grading;
        renderer->renderFrame(view, true);
        ImageRgba8 image;
        std::string error;
        REQUIRE_MESSAGE(renderer->readLastCapture(&image, &error), error);
        const uint8_t *p = image.pixel(11, 17);
        return {p[0], p[1], p[2]};
    }
};

int encode8(double linear) {
    linear = std::clamp(linear, 0.0, 1.0);
    const double e = linear <= 0.0031308 ? linear * 12.92 : 1.055 * std::pow(linear, 1.0 / 2.4) - 0.055;
    return static_cast<int>(std::lround(e * 255.0));
}

std::string cubeText(int size, bool invert) {
    std::string text = std::format("TITLE \"test\"\n# comment\nLUT_3D_SIZE {}\n", size);
    for (int b = 0; b < size; ++b) {
        for (int g = 0; g < size; ++g) {
            for (int r = 0; r < size; ++r) {
                const float d = static_cast<float>(size - 1);
                float v[3] = {static_cast<float>(r) / d, static_cast<float>(g) / d, static_cast<float>(b) / d};
                if (invert) {
                    for (float &x : v) {
                        x = 1.0f - x;
                    }
                }
                text += std::format("{} {} {}\n", v[0], v[1], v[2]);
            }
        }
    }
    return text;
}

} // namespace

TEST_CASE("Grading: a default grading is the identity and disabled grading ignores its values") {
    ColorGrading g;
    g.enabled = true;
    const glm::vec3 c(0.2f, 0.5f, 0.9f);
    const glm::vec3 out = gradeColor(g, c);
    CHECK(out.x == doctest::Approx(c.x).epsilon(1e-5));
    CHECK(out.y == doctest::Approx(c.y).epsilon(1e-5));
    CHECK(out.z == doctest::Approx(c.z).epsilon(1e-5));
    g.enabled = false;
    g.saturation = 0.0f;
    CHECK(gradeColor(g, c) == c);
}

TEST_CASE("Grading: saturation 0 gives grey, gain scales, warm temperature raises red over blue") {
    ColorGrading g;
    g.enabled = true;
    g.saturation = 0.0f;
    const glm::vec3 grey = gradeColor(g, glm::vec3(0.8f, 0.2f, 0.1f));
    CHECK(grey.x == doctest::Approx(grey.y));
    CHECK(grey.y == doctest::Approx(grey.z));
    g.saturation = 1.0f;
    g.gain = glm::vec3(0.5f);
    CHECK(gradeColor(g, glm::vec3(0.8f)).x == doctest::Approx(0.4f).epsilon(1e-4));
    g.gain = glm::vec3(1.0f);
    g.temperature = 1.0f;
    const glm::vec3 warm = gradeColor(g, glm::vec3(0.4f));
    CHECK(warm.x > warm.z);
}

TEST_CASE("Grading: a cube file parses, resamples to 32 and refuses bad files with a line number") {
    GradingLut lut;
    std::string error;
    REQUIRE_MESSAGE(parseCubeLut(cubeText(2, true), &lut, &error), error);
    CHECK(lut.size == GRADING_LUT_SIZE);
    CHECK(lut.rgb.size() == 32u * 32u * 32u * 3u);
    CHECK(lut.rgb[0] == doctest::Approx(1.0f)); // black maps to white in the inverted LUT
    CHECK(lut.rgb[lut.rgb.size() - 1] == doctest::Approx(0.0f));
    REQUIRE(parseCubeLut(cubeText(32, false), &lut, &error));
    CHECK(lut.rgb[3 * 5] == doctest::Approx(5.0f / 31.0f).epsilon(1e-4));
    CHECK_FALSE(parseCubeLut("LUT_1D_SIZE 4\n0 0 0\n", &lut, &error));
    CHECK(error.find("1D") != std::string::npos);
    CHECK_FALSE(parseCubeLut("LUT_3D_SIZE 2\n0 0 0\n1 1\n", &lut, &error));
    CHECK(error.find("line 3") != std::string::npos);
    CHECK_FALSE(parseCubeLut("LUT_3D_SIZE 2\n0 0 0\n", &lut, &error)); // too few lines
}

TEST_CASE("Grading: boxVolumeWeight is 1 deep inside, falls to 0 at the faces and is 0 outside") {
    float model[16];
    const glm::mat4 m = glm::scale(glm::translate(glm::mat4(1.0f), glm::vec3(10, 0, 0)), glm::vec3(10.0f));
    for (int i = 0; i < 16; ++i) {
        model[i] = m[i / 4][i % 4];
    }
    CHECK(boxVolumeWeight(model, 2.0f, glm::vec3(10, 0, 0)) == doctest::Approx(1.0f));
    CHECK(boxVolumeWeight(model, 2.0f, glm::vec3(14, 0, 0)) == doctest::Approx(0.5f)); // 1 m inside the face of a 5 m half size
    CHECK(boxVolumeWeight(model, 2.0f, glm::vec3(16, 0, 0)) == 0.0f);
    CHECK(boxVolumeWeight(model, 0.0f, glm::vec3(14.9f, 0, 0)) == 1.0f); // hard edge
}

TEST_CASE("Grading: blendGrading mixes the numbers and treats a disabled side as the identity") {
    ColorGrading a;
    ColorGrading b;
    b.enabled = true;
    b.saturation = 0.0f;
    b.temperature = 1.0f;
    const ColorGrading half = blendGrading(a, b, 0.5f);
    CHECK(half.enabled);
    CHECK(half.saturation == doctest::Approx(0.5f));
    CHECK(half.temperature == doctest::Approx(0.5f));
    CHECK(blendGrading(a, b, 0.0f).saturation == doctest::Approx(1.0f));
    CHECK(blendGrading(a, b, 1.0f).saturation == doctest::Approx(0.0f));
    CHECK_FALSE(blendGrading(a, a, 0.5f).enabled);
}

TEST_CASE("Grading: the shader matches the CPU mirror, and disabled grading is pixel identical to none") {
    CleanRun clean;
    Rig rig;
    const glm::vec3 colors[] = {{0.05f, 0.1f, 0.02f}, {0.18f, 0.18f, 0.18f}, {0.6f, 0.3f, 0.1f}, {0.9f, 0.8f, 0.7f}};

    // disabled (with non-identity values) equals the default
    ColorGrading off;
    off.saturation = 0.0f;
    off.temperature = 1.0f;
    for (const glm::vec3 &c : colors) {
        CHECK(rig.render(c, off) == rig.render(c, ColorGrading{}));
    }

    ColorGrading g;
    g.enabled = true;
    g.temperature = 0.4f;
    g.tint = -0.2f;
    g.lift = glm::vec3(0.02f, 0.0f, 0.04f);
    g.gamma = glm::vec3(1.2f, 1.0f, 0.9f);
    g.gain = glm::vec3(1.1f, 1.0f, 0.9f);
    g.contrast = 1.3f;
    g.saturation = 0.7f;
    int worst = 0;
    for (const glm::vec3 &c : colors) {
        const glm::ivec3 gpu = rig.render(c, g);
        const glm::vec3 cpu = gradeColor(g, c);
        for (int i = 0; i < 3; ++i) {
            const int want = encode8(cpu[i]);
            worst = std::max(worst, std::abs(gpu[i] - want));
            CHECK_MESSAGE(std::abs(gpu[i] - want) <= 2, "colour " << c.x << "," << c.y << "," << c.z << " channel " << i << ": GPU " << gpu[i] << ", CPU " << want);
        }
    }

    // an inverting LUT
    auto lut = std::make_shared<GradingLut>();
    std::string error;
    REQUIRE_MESSAGE(parseCubeLut(cubeText(32, true), lut.get(), &error), error);
    ColorGrading withLut;
    withLut.enabled = true;
    withLut.lut = lut;
    for (const glm::vec3 &c : colors) {
        const glm::ivec3 gpu = rig.render(c, withLut);
        const glm::vec3 cpu = gradeColor(withLut, c);
        for (int i = 0; i < 3; ++i) {
            const int want = encode8(cpu[i]);
            worst = std::max(worst, std::abs(gpu[i] - want));
            CHECK_MESSAGE(std::abs(gpu[i] - want) <= 3, "LUT colour " << c.x << " channel " << i << ": GPU " << gpu[i] << ", CPU " << want);
        }
        // inverted: the sRGB-encoded result is 255 - the encoded input
        CHECK(std::abs(gpu.x - (255 - encode8(c.x))) <= 3);
    }
    MESSAGE("largest GPU/CPU difference " << worst << " / 255");
}
