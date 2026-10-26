// GTAO (Task 11.7, decision 098): an open flat plane stays white in the occlusion, a wall corner and the gap under a slab do not, and render.gtao off
// draws the old picture (no pass runs, nothing changes).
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
        path = fs::temp_directory_path() / ("stok_gtao_test_" + std::to_string(counter++) + "_" +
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

RenderView viewOf(const TestScene &test, bool gtao, DebugView debug) {
    RenderView view{.clearColor = {0.0f, 0.0f, 0.0f, 1.0f}};
    const glm::mat4 viewProjection = cameraViewProjection(test.camera, static_cast<float>(WIDTH) / HEIGHT);
    std::memcpy(view.list.camera.viewProjection, &viewProjection[0][0], 16 * sizeof(float));
    std::copy(&test.camera.position[0], &test.camera.position[0] + 3, view.list.camera.position);
    std::copy(test.ambient, test.ambient + 3, view.list.ambient);
    view.list.draws = test.draws;
    view.list.lights = test.lights;
    view.gtao = gtao;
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

} // namespace

TEST_CASE("Gtao: open flat ground stays white and creases get dark") {
    CleanRun clean;
    Scene scene;
    std::string error;
    TestScene test;
    REQUIRE_MESSAGE(buildTestScene(*scene.renderer, "gtao", &test, &error), error);
    scene.renderer->renderFrame(viewOf(test, true, DebugView::Gtao), true);
    const ImageRgba8 image = scene.capture();
    REQUIRE(image.valid());
    // the bottom rows are open ground far from every object: the occlusion is 1 within the tolerance of the filter
    int lowest = 255;
    for (uint32_t y = HEIGHT - 30; y < HEIGHT; ++y) {
        for (uint32_t x = 0; x < WIDTH; ++x) {
            lowest = std::min<int>(lowest, image.pixel(x, y)[0]);
        }
    }
    CHECK(lowest >= 236); // 0.925
    // the whole picture has creases clearly darker than that (the wall base, under the boxes and the slab)
    int darkest = 255;
    for (uint32_t y = 0; y < HEIGHT; ++y) {
        for (uint32_t x = 0; x < WIDTH; ++x) {
            if (image.pixel(x, y)[2] > 80) { // not the sky
                darkest = std::min<int>(darkest, image.pixel(x, y)[0]);
            }
        }
    }
    CHECK(darkest <= 200);
    const nlohmann::json counters = scene.stats();
    CHECK(counters["render.gtao.active"] == 1);
}

TEST_CASE("Gtao: the cvar off is the old picture and runs no pass") {
    CleanRun clean;
    Scene scene;
    std::string error;
    TestScene test;
    REQUIRE_MESSAGE(buildTestScene(*scene.renderer, "gtao", &test, &error), error);
    scene.renderer->renderFrame(viewOf(test, false, DebugView::None), true);
    const ImageRgba8 off = scene.capture();
    nlohmann::json counters = scene.stats();
    CHECK(counters["render.gtao.active"] == 0);
    scene.renderer->renderFrame(viewOf(test, true, DebugView::None), true);
    const ImageRgba8 on = scene.capture();
    counters = scene.stats();
    CHECK(counters["render.gtao.active"] == 1);
    CHECK(maxDifference(off, on) > 10);
    scene.renderer->renderFrame(viewOf(test, false, DebugView::None), true);
    CHECK(maxDifference(off, scene.capture()) == 0);
}
