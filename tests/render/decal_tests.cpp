// Decals (Task 11.5, decision 096): the lit shader applies box-projected decals listed per cluster. The picture changes only where a decal is, the
// newest decalLimit are kept, the stats are right and the debug view runs by itself.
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
        path = fs::temp_directory_path() / ("stok_decal_test_" + std::to_string(counter++) + "_" +
                                            std::to_string(fs::file_time_type::clock::now().time_since_epoch().count()));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

constexpr uint32_t WIDTH = 160;
constexpr uint32_t HEIGHT = 90;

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

RenderView viewOf(const TestScene &test, const std::vector<RenderDecal> &decals, bool enabled) {
    RenderView view{.clearColor = {0.0f, 0.0f, 0.0f, 1.0f}};
    const glm::mat4 viewProjection = cameraViewProjection(test.camera, static_cast<float>(WIDTH) / HEIGHT);
    std::memcpy(view.list.camera.viewProjection, &viewProjection[0][0], 16 * sizeof(float));
    std::copy(&test.camera.position[0], &test.camera.position[0] + 3, view.list.camera.position);
    std::copy(test.ambient, test.ambient + 3, view.list.ambient);
    view.list.draws = test.draws;
    view.list.lights = test.lights;
    view.list.decals = decals;
    view.decals = enabled;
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

} // namespace

TEST_CASE("Decals: they change the picture only when on and only where they are") {
    CleanRun clean;
    Scene scene;
    std::string error;
    TestScene test;
    REQUIRE_MESSAGE(buildTestScene(*scene.renderer, "decals", &test, &error), error);
    REQUIRE(test.decals.size() == 9);
    scene.renderer->renderFrame(viewOf(test, {}, true), true);
    const ImageRgba8 plain = scene.capture();
    scene.renderer->renderFrame(viewOf(test, test.decals, false), true);
    const ImageRgba8 off = scene.capture();
    CHECK(maxDifference(plain, off) == 0); // render.decals off: the list is ignored
    nlohmann::json counters = scene.stats();
    CHECK(counters["render.decals.active"] == 0);
    CHECK(counters["render.decals.count"] == 0);
    scene.renderer->renderFrame(viewOf(test, test.decals, true), true);
    const ImageRgba8 on = scene.capture();
    CHECK(maxDifference(plain, on) > 40);
    counters = scene.stats();
    CHECK(counters["render.decals.active"] == 1);
    CHECK(counters["render.decals.count"] == 9);
    CHECK(counters["render.decals.submitted"] == 9);
    CHECK(counters["render.decals.dropped"] == 0);
    // decals on with an empty list is the plain picture too
    scene.renderer->renderFrame(viewOf(test, {}, true), true);
    CHECK(maxDifference(plain, scene.capture()) == 0);
}

TEST_CASE("Decals: only the newest limit are kept and the far ones are dropped") {
    CleanRun clean;
    Scene scene;
    std::string error;
    TestScene test;
    REQUIRE_MESSAGE(buildTestScene(*scene.renderer, "decals", &test, &error), error);
    RenderView view = viewOf(test, test.decals, true);
    view.decalLimit = 4;
    scene.renderer->renderFrame(view, false);
    nlohmann::json counters = scene.stats();
    CHECK(counters["render.decals.submitted"] == 9);
    CHECK(counters["render.decals.count"] == 4);
    CHECK(counters["render.decals.dropped"] == 5);
    view.decalLimit = 256;
    std::vector<RenderDecal> far = test.decals;
    far[0].fadeDistance = 0.5f; // the camera is further than this from the first decal
    view.list.decals = far;
    scene.renderer->renderFrame(view, false);
    counters = scene.stats();
    CHECK(counters["render.decals.count"] == 8);
    CHECK(counters["render.decals.dropped"] == 1);
    CHECK(counters["render.decals.droppedTotal"] == 6);
}

TEST_CASE("Decals: the stats describe the lists") {
    CleanRun clean;
    Scene scene;
    std::string error;
    TestScene test;
    REQUIRE_MESSAGE(buildTestScene(*scene.renderer, "decals", &test, &error), error);
    const RenderView view = viewOf(test, test.decals, true);
    for (int i = 0; i < 4; ++i) { // the GPU counters of a frame slot arrive when the slot is prepared again
        scene.renderer->renderFrame(view, false);
    }
    const nlohmann::json counters = scene.stats();
    CHECK(counters["render.decals.frames"] == 4);
    CHECK(counters["render.decals.shaded"] == 36);
    CHECK(counters["render.decals.clustersHit"] > 20);
    CHECK(counters["render.decals.entries"] >= counters["render.decals.clustersHit"]);
    CHECK(counters["render.decals.maxPerCluster"] >= 1);
    CHECK(counters["render.decals.maxPerCluster"] <= 16);
    CHECK(counters["render.decals.overflow"] == 0);
}

TEST_CASE("Decals: a cluster that wants too many decals counts the overflow") {
    CleanRun clean;
    Scene scene;
    std::string error;
    TestScene test;
    REQUIRE_MESSAGE(buildTestScene(*scene.renderer, "decals", &test, &error), error);
    const std::vector<RenderDecal> pile(40, test.decals[0]);
    const RenderView view = viewOf(test, pile, true);
    for (int i = 0; i < 4; ++i) {
        scene.renderer->renderFrame(view, false);
    }
    const nlohmann::json counters = scene.stats();
    CHECK(counters["render.decals.count"] == 40);
    CHECK(counters["render.decals.maxPerCluster"] == 40);
    CHECK(counters["render.decals.overflow"] >= 24);
}

TEST_CASE("Decals: the debug view runs by itself") {
    CleanRun clean;
    Scene scene;
    std::string error;
    TestScene test;
    REQUIRE_MESSAGE(buildTestScene(*scene.renderer, "decals", &test, &error), error);
    RenderView view = viewOf(test, test.decals, false);
    view.debugView = DebugView::Decals;
    scene.renderer->renderFrame(view, true);
    const ImageRgba8 image = scene.capture();
    const nlohmann::json counters = scene.stats();
    CHECK(counters["render.decals.active"] == 1);
    CHECK(std::string(debugViewName(DebugView::Decals)) == "decals");
    DebugView parsed = DebugView::None;
    CHECK(parseDebugView("decals", &parsed, nullptr));
    CHECK(parsed == DebugView::Decals);
    bool varies = false;
    for (size_t i = 4; i < image.pixels.size() && !varies; i += 4) {
        varies = image.pixels[i] != image.pixels[0] || image.pixels[i + 1] != image.pixels[1] || image.pixels[i + 2] != image.pixels[2];
    }
    CHECK(varies);
}
