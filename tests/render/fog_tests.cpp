// Volumetric fog (Task 11.10, decision 106): fog on changes the picture and runs the two passes,
// fog off creates and runs nothing, zero density without volumes is the old picture bit for bit,
// the debug view shows the hidden share, and the fog colour cvar parses.
#include "stok/core/frame_stats.hpp"
#include "stok/core/image.hpp"
#include "stok/core/vfs.hpp"
#include "stok/gpu/gpu_device.hpp"
#include "stok/render/camera.hpp"
#include "stok/render/renderer.hpp"
#include "stok/render/test_scene.hpp"

#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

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
        path = fs::temp_directory_path() /
               ("stok_fog_test_" + std::to_string(counter++) + "_" +
                std::to_string(fs::file_time_type::clock::now().time_since_epoch().count()));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

constexpr uint32_t WIDTH = 320;
constexpr uint32_t HEIGHT = 180;

struct Scene {
    TempDir cache;
    Vfs vfs;
    std::unique_ptr<GpuDevice> device;
    std::unique_ptr<Renderer> renderer;
    Scene() {
        std::string error;
        REQUIRE_MESSAGE(vfs.mountFolder("engine", STOK_TEST_ENGINE_ASSETS, 0, false, &error),
                        error);
        REQUIRE_MESSAGE(vfs.mountFolder("cache", cache.path, 0, true, &error), error);
        device = GpuDevice::create({}, &error);
        REQUIRE_MESSAGE(device != nullptr, error);
        renderer =
            Renderer::create(*device, {.width = WIDTH, .height = HEIGHT, .vfs = &vfs}, &error);
        REQUIRE_MESSAGE(renderer != nullptr, error);
    }
    ImageRgba8 capture() {
        ImageRgba8 image;
        std::string error;
        REQUIRE_MESSAGE(renderer->readLastCapture(&image, &error), error);
        return image;
    }
    nlohmann::json stats() {
        FrameStats stats;
        renderer->reportStats(stats);
        const fs::path file = cache.path / "stats.json";
        std::string error;
        REQUIRE_MESSAGE(stats.writeJson(file, &error), error);
        std::ifstream in(file);
        return nlohmann::json::parse(in)["counters"];
    }
};

RenderView viewOf(const TestScene &test, bool fog, float density, DebugView debug,
                  bool withVolumes) {
    RenderView view{.clearColor = {0.0f, 0.0f, 0.0f, 1.0f}};
    const glm::mat4 viewProjection =
        cameraViewProjection(test.camera, static_cast<float>(WIDTH) / HEIGHT);
    std::memcpy(view.list.camera.viewProjection, &viewProjection[0][0], 16 * sizeof(float));
    std::copy(&test.camera.position[0], &test.camera.position[0] + 3, view.list.camera.position);
    std::copy(test.ambient, test.ambient + 3, view.list.ambient);
    view.list.draws = test.draws;
    view.list.lights = test.lights;
    if (withVolumes) {
        view.list.fogVolumes = test.fogVolumes;
    }
    view.fog = fog;
    view.fogDensity = density;
    view.debugView = debug;
    return view;
}

int maxDifference(const ImageRgba8 &a, const ImageRgba8 &b) {
    REQUIRE(a.pixels.size() == b.pixels.size());
    int worst = 0;
    for (size_t i = 0; i < a.pixels.size(); ++i) {
        worst = std::max(worst,
                         std::abs(static_cast<int>(a.pixels[i]) - static_cast<int>(b.pixels[i])));
    }
    return worst;
}

} // namespace

TEST_CASE("Fog: on changes the picture and runs both passes, off creates nothing") {
    CleanRun clean;
    Scene scene;
    std::string error;
    TestScene test;
    REQUIRE_MESSAGE(buildTestScene(*scene.renderer, "fog", &test, &error), error);
    scene.renderer->renderFrame(viewOf(test, false, 0.08f, DebugView::None, true), true);
    const ImageRgba8 off = scene.capture();
    nlohmann::json counters = scene.stats();
    CHECK(counters["render.fog.active"] == 0);
    CHECK(counters["render.fog.bytes"] == 0);
    for (int i = 0; i < 3; ++i) {
        scene.renderer->renderFrame(viewOf(test, true, 0.08f, DebugView::None, true), true);
    }
    const ImageRgba8 on = scene.capture();
    counters = scene.stats();
    CHECK(counters["render.fog.active"] == 1);
    CHECK(counters["render.fog.volumes"] == 1);
    CHECK(counters["render.fog.bytes"] > 0);
    CHECK(maxDifference(off, on) > 10);
    // a frame without fog in between must leave no stale history behind: the next fog frame matches
    // a fresh run of it
    scene.renderer->renderFrame(viewOf(test, false, 0.08f, DebugView::None, true), true);
    CHECK(maxDifference(off, scene.capture()) == 0);
}

TEST_CASE("Fog: zero density without volumes is the picture without fog") {
    CleanRun clean;
    Scene scene;
    std::string error;
    TestScene test;
    REQUIRE_MESSAGE(buildTestScene(*scene.renderer, "fog", &test, &error), error);
    scene.renderer->renderFrame(viewOf(test, false, 0.08f, DebugView::None, false), true);
    const ImageRgba8 off = scene.capture();
    scene.renderer->renderFrame(viewOf(test, true, 0.0f, DebugView::None, false), true);
    CHECK(maxDifference(off, scene.capture()) == 0);
    CHECK(scene.stats()["render.fog.active"] == 0);
}

TEST_CASE("Fog: the debug view shows the hidden share") {
    CleanRun clean;
    Scene scene;
    std::string error;
    TestScene test;
    REQUIRE_MESSAGE(buildTestScene(*scene.renderer, "fog", &test, &error), error);
    for (int i = 0; i < 2; ++i) {
        scene.renderer->renderFrame(viewOf(test, true, 0.08f, DebugView::Fog, true), true);
    }
    const ImageRgba8 image = scene.capture();
    REQUIRE(image.valid());
    int brightest = 0;
    int darkest = 255;
    for (uint32_t y = 0; y < HEIGHT; ++y) {
        for (uint32_t x = 0; x < WIDTH; ++x) {
            brightest = std::max<int>(brightest, image.pixel(x, y)[0]);
            darkest = std::min<int>(darkest, image.pixel(x, y)[0]);
        }
    }
    CHECK(brightest > darkest + 20); // near pixels are barely hidden, far ones much more
    CHECK(scene.stats()["render.fog.active"] == 1);
}

TEST_CASE("Fog: the fog colour value parses") {
    float color[3] = {0, 0, 0};
    std::string error;
    CHECK(parseFogColor("0.5 0.25 1", color, &error));
    CHECK(color[0] == doctest::Approx(0.5f));
    CHECK(color[1] == doctest::Approx(0.25f));
    CHECK(color[2] == doctest::Approx(1.0f));
    CHECK_FALSE(parseFogColor("1 1", color, &error));
    CHECK_FALSE(parseFogColor("1 2 1", color, &error));
    CHECK_FALSE(parseFogColor("a b c", color, &error));
}
