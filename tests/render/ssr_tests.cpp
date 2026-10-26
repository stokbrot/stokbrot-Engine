// Screen-space reflections (Task 11.8b, decision 102): with the cvar off nothing is created and the picture is the old one, with it on the mirror floor shows the
// boxes standing on it (the colour of the box is in the reflection), the debug view shows what was traced, and a rough or sky-only scene is left alone.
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
#include <span>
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
        path = fs::temp_directory_path() / ("stok_ssr_test_" + std::to_string(counter++) + "_" +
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
        REQUIRE_MESSAGE(vfs.mountFolder("engine", STOK_TEST_ENGINE_ASSETS, 0, false, &error), error);
        REQUIRE_MESSAGE(vfs.mountFolder("cache", cache.path, 0, true, &error), error);
        device = GpuDevice::create({}, &error);
        REQUIRE_MESSAGE(device != nullptr, error);
        renderer = Renderer::create(*device, {.width = WIDTH, .height = HEIGHT, .vfs = &vfs}, &error);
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

RenderView viewOf(const TestScene &test, bool ssr, DebugView debug = DebugView::None, EnvironmentMode mode = EnvironmentMode::Sky) {
    RenderView view{.clearColor = {0.0f, 0.0f, 0.0f, 1.0f}};
    const glm::mat4 viewProjection = cameraViewProjection(test.camera, static_cast<float>(WIDTH) / HEIGHT);
    std::memcpy(view.list.camera.viewProjection, &viewProjection[0][0], 16 * sizeof(float));
    std::memcpy(view.list.camera.previousViewProjection, &viewProjection[0][0], 16 * sizeof(float)); // the camera stands still
    std::copy(&test.camera.position[0], &test.camera.position[0] + 3, view.list.camera.position);
    view.list.draws = test.draws;
    view.list.lights = test.lights;
    view.list.reflectionProbes = test.reflectionProbes;
    view.environment.mode = mode;
    view.taa = false;
    view.reflectionProbes = !test.reflectionProbes.empty();
    view.ssr = ssr;
    view.debugView = debug;
    return view;
}

int maxDifference(const ImageRgba8 &a, const ImageRgba8 &b) {
    REQUIRE(a.pixels.size() == b.pixels.size());
    int worst = 0;
    for (size_t i = 0; i < a.pixels.size(); ++i) {
        worst = std::max(worst, std::abs(static_cast<int>(a.pixels[i]) - static_cast<int>(b.pixels[i])));
    }
    return worst;
}

// Several frames: the first one has no history to reflect.
ImageRgba8 render(Scene &scene, const RenderView &view, int frames = 5) {
    for (int i = 0; i < frames; ++i) {
        scene.renderer->renderFrame(view, true);
    }
    return scene.capture();
}

void pixelAt(const ImageRgba8 &image, uint32_t x, uint32_t y, int *rgb) {
    const size_t at = (static_cast<size_t>(y) * image.width + x) * 4;
    for (int c = 0; c < 3; ++c) {
        rgb[c] = image.pixels[at + c];
    }
}

} // namespace

TEST_CASE("Ssr: off creates nothing and equals a scene the effect cannot run in") {
    CleanRun clean;
    Scene scene;
    std::string error;
    for (const char *name : {"spheres", "probes"}) {
        TestScene test;
        REQUIRE_MESSAGE(buildTestScene(*scene.renderer, name, &test, &error), error);
        const ImageRgba8 off = render(scene, viewOf(test, false));
        REQUIRE(off.valid());
        nlohmann::json counters = scene.stats();
        CHECK(counters["render.ssr.active"] == 0);
        CHECK(counters["render.ssr.bytes"] == 0); // nothing was created
        CHECK(counters["render.ssr.frames"] == 0);
        // without environment lighting the effect does not run: the same picture with the cvar on
        const ImageRgba8 unlitEnvOff = render(scene, viewOf(test, false, DebugView::None, EnvironmentMode::Off));
        const ImageRgba8 unlitEnvOn = render(scene, viewOf(test, true, DebugView::None, EnvironmentMode::Off));
        CHECK(maxDifference(unlitEnvOff, unlitEnvOn) == 0);
        counters = scene.stats();
        CHECK(counters["render.ssr.active"] == 0);
    }
}

TEST_CASE("Ssr: the mirror floor shows the box standing on it, and differs from the picture without") {
    CleanRun clean;
    Scene scene;
    std::string error;
    TestScene test;
    REQUIRE_MESSAGE(buildTestScene(*scene.renderer, "ssr", &test, &error), error);
    const ImageRgba8 off = render(scene, viewOf(test, false));
    const ImageRgba8 on = render(scene, viewOf(test, true));
    REQUIRE(off.valid());
    CHECK(maxDifference(off, on) > 40);
    // under the red box (x 90..130 on the screen) the floor mirrors it: red in the reflection, not in the picture without
    int offRgb[3], onRgb[3];
    pixelAt(off, 110, 125, offRgb);
    pixelAt(on, 110, 125, onRgb);
    CHECK_MESSAGE((onRgb[0] > onRgb[1] + 40 && onRgb[0] > onRgb[2] + 40), "reflection of the red box: " << onRgb[0] << " " << onRgb[1] << " " << onRgb[2]);
    CHECK_MESSAGE((!(offRgb[0] > offRgb[1] + 40 && offRgb[0] > offRgb[2] + 40)), "without ssr: " << offRgb[0] << " " << offRgb[1] << " " << offRgb[2]);
    // under the green box (x 180..205): green
    pixelAt(on, 192, 120, onRgb);
    CHECK_MESSAGE((onRgb[1] > onRgb[0] + 30 && onRgb[1] > onRgb[2] + 30), "reflection of the green box: " << onRgb[0] << " " << onRgb[1] << " " << onRgb[2]);
    const nlohmann::json counters = scene.stats();
    CHECK(counters["render.ssr.active"] == 1);
    CHECK(counters["render.ssr.frames"] == 5);
    CHECK(counters["render.ssr.bytes"].get<int64_t>() > 0);
    CHECK(counters["render.ssr.maxSteps"] == 48);
}

TEST_CASE("Ssr: the debug view runs the passes with the cvar off and marks the traced pixels") {
    CleanRun clean;
    Scene scene;
    std::string error;
    TestScene test;
    REQUIRE_MESSAGE(buildTestScene(*scene.renderer, "ssr", &test, &error), error);
    const ImageRgba8 view = render(scene, viewOf(test, false, DebugView::Ssr));
    REQUIRE(view.valid());
    int rgb[3];
    pixelAt(view, 110, 125, rgb); // the floor under the red box: traced, the ray hit
    CHECK_MESSAGE((rgb[1] > 100 && rgb[0] < 40), "hit: " << rgb[0] << " " << rgb[1] << " " << rgb[2]);
    pixelAt(view, 20, 170, rgb); // the floor in front: the ray goes up into the sky and misses
    CHECK_MESSAGE((rgb[0] > 100 && rgb[1] < 20), "miss: " << rgb[0] << " " << rgb[1] << " " << rgb[2]);
    CHECK(scene.stats()["render.ssr.active"] == 1);
}

TEST_CASE("Ssr: a change of the render scale keeps the pyramid and the history valid") {
    CleanRun clean;
    Scene scene;
    std::string error;
    TestScene test;
    REQUIRE_MESSAGE(buildTestScene(*scene.renderer, "ssr", &test, &error), error);
    const ImageRgba8 before = render(scene, viewOf(test, true));
    RenderView smaller = viewOf(test, true);
    smaller.renderScale = 0.75f;
    const ImageRgba8 scaled = render(scene, smaller);
    CHECK(scene.stats()["render.scale.internalWidth"] == 240);
    CHECK(scene.stats()["render.ssr.active"] == 1);
    const ImageRgba8 after = render(scene, viewOf(test, true));
    REQUIRE(scaled.valid());
    CHECK(maxDifference(before, after) <= 8);
}
