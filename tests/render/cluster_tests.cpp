// Clustered lights (Task 11.4, decision 095): the picture is the same with the lit shader looping over a cluster's list as over every light, more
// lights than MAX_SHADED_LIGHTS are shaded, the stats are right and a cluster that wants too many lights counts the overflow.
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
        path = fs::temp_directory_path() / ("stok_cluster_test_" + std::to_string(counter++) + "_" +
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

RenderView viewOf(const TestScene &test, const std::vector<RenderLight> &lights, bool clustered) {
    RenderView view{.clearColor = {0.0f, 0.0f, 0.0f, 1.0f}};
    const glm::mat4 viewProjection = cameraViewProjection(test.camera, static_cast<float>(WIDTH) / HEIGHT);
    std::memcpy(view.list.camera.viewProjection, &viewProjection[0][0], 16 * sizeof(float));
    std::copy(&test.camera.position[0], &test.camera.position[0] + 3, view.list.camera.position);
    std::copy(test.ambient, test.ambient + 3, view.list.ambient);
    view.list.draws = test.draws;
    view.list.lights = lights;
    view.clustered = clustered;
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

TEST_CASE("Clusters: the picture is the same with and without clustered lights") {
    CleanRun clean;
    Scene scene;
    for (const char *name : {"spheres", "local_shadows", "many_lights"}) {
        CAPTURE(name);
        std::string error;
        TestScene test;
        REQUIRE_MESSAGE(buildTestScene(*scene.renderer, name, &test, &error), error);
        REQUIRE(!test.lights.empty());
        scene.renderer->renderFrame(viewOf(test, test.lights, false), true);
        const ImageRgba8 plain = scene.capture();
        scene.renderer->renderFrame(viewOf(test, test.lights, true), true);
        const ImageRgba8 clustered = scene.capture();
        CHECK(maxDifference(plain, clustered) <= 2);
        const nlohmann::json counters = scene.stats();
        CHECK(counters["render.clusters.active"] == 1);
        // the picture must show light at all (a black picture would match a broken clustered one)
        int brightest = 0;
        for (const uint8_t value : plain.pixels) {
            brightest = std::max(brightest, static_cast<int>(value));
        }
        CHECK(brightest > 60);
    }
}

TEST_CASE("Clusters: more lights than the plain limit are all shaded") {
    CleanRun clean;
    Scene scene;
    std::string error;
    TestScene test;
    REQUIRE_MESSAGE(buildTestScene(*scene.renderer, "spheres", &test, &error), error);
    REQUIRE(test.lights.size() == 2);
    const uint32_t total = MAX_SHADED_LIGHTS + 44;
    const std::vector<RenderLight> many(total, test.lights[1]);
    scene.renderer->renderFrame(viewOf(test, many, true), false);
    nlohmann::json counters = scene.stats();
    CHECK(counters["render.lights.shaded"] == total);
    CHECK(counters["render.lights.dropped"] == 0);
    CHECK(counters["render.clusters.lights"] == total);
    scene.renderer->renderFrame(viewOf(test, many, false), false);
    counters = scene.stats();
    CHECK(counters["render.lights.shaded"] == total + MAX_SHADED_LIGHTS);
    CHECK(counters["render.lights.dropped"] == 44);
    CHECK(counters["render.clusters.active"] == 0);
    const std::vector<RenderLight> tooMany(MAX_CLUSTERED_LIGHTS + 5, test.lights[1]);
    scene.renderer->renderFrame(viewOf(test, tooMany, true), false);
    counters = scene.stats();
    CHECK(counters["render.lights.dropped"] == 44 + 5);
    CHECK(counters["render.clusters.lights"] == MAX_CLUSTERED_LIGHTS);
}

TEST_CASE("Clusters: the stats describe the lists") {
    CleanRun clean;
    Scene scene;
    std::string error;
    TestScene test;
    REQUIRE_MESSAGE(buildTestScene(*scene.renderer, "many_lights", &test, &error), error);
    REQUIRE(test.lights.size() == 240);
    const RenderView view = viewOf(test, test.lights, true);
    for (int i = 0; i < 4; ++i) { // the GPU's counters of a frame slot arrive when the slot is prepared again
        scene.renderer->renderFrame(view, false);
    }
    nlohmann::json counters = scene.stats();
    CHECK(counters["render.clusters.active"] == 1);
    CHECK(counters["render.clusters.lights"] == 240);
    CHECK(counters["render.clusters.overflow"] == 0);
    CHECK(counters["render.clusters.bytes"] > 1000000);
    CHECK(counters["render.clusters.clustersLit"] > 100);
    CHECK(counters["render.clusters.entries"] >= counters["render.clusters.clustersLit"]);
    CHECK(counters["render.clusters.maxPerCluster"] >= 1);
    CHECK(counters["render.clusters.maxPerCluster"] <= 64);
    RenderView off = view;
    off.clustered = false;
    scene.renderer->renderFrame(off, false);
    counters = scene.stats();
    CHECK(counters["render.clusters.active"] == 0);
}

TEST_CASE("Clusters: a cluster that wants too many lights counts the overflow") {
    CleanRun clean;
    Scene scene;
    std::string error;
    TestScene test;
    REQUIRE_MESSAGE(buildTestScene(*scene.renderer, "spheres", &test, &error), error);
    RenderLight bulb;
    bulb.type = LightType::Point;
    bulb.position[0] = 0.0f;
    bulb.position[1] = 1.0f;
    bulb.position[2] = 0.0f;
    bulb.range = 6.0f;
    bulb.intensity = 1.0f;
    std::vector<RenderLight> lights(100, bulb);
    const RenderView view = viewOf(test, lights, true);
    for (int i = 0; i < 4; ++i) {
        scene.renderer->renderFrame(view, false);
    }
    const nlohmann::json counters = scene.stats();
    CHECK(counters["render.clusters.maxPerCluster"] == 100);
    CHECK(counters["render.clusters.overflow"] >= 36); // at least one cluster lost 100 - 64 lights
    CHECK(counters["render.clusters.overflow"] % 36 == 0);
}

TEST_CASE("Clusters: the debug view runs the pass by itself") {
    CleanRun clean;
    Scene scene;
    std::string error;
    TestScene test;
    REQUIRE_MESSAGE(buildTestScene(*scene.renderer, "many_lights", &test, &error), error);
    RenderView view = viewOf(test, test.lights, false);
    view.debugView = DebugView::Clusters;
    scene.renderer->renderFrame(view, true);
    const ImageRgba8 image = scene.capture();
    const nlohmann::json counters = scene.stats();
    CHECK(counters["render.clusters.active"] == 1);
    CHECK(std::string(debugViewName(DebugView::Clusters)) == "clusters");
    DebugView parsed = DebugView::None;
    CHECK(parseDebugView("clusters", &parsed, nullptr));
    CHECK(parsed == DebugView::Clusters);
    // the heat map is not one flat colour
    bool varies = false;
    for (size_t i = 4; i < image.pixels.size() && !varies; i += 4) {
        varies = image.pixels[i] != image.pixels[0] || image.pixels[i + 1] != image.pixels[1] || image.pixels[i + 2] != image.pixels[2];
    }
    CHECK(varies);
}
