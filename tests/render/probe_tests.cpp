// Reflection probes (Task 11.8a, decision 100): a probe is baked once and again on a change or a request, the room's walls show in the baked map the
// right way round and in the lit picture, and without probes (or with the cvar off) nothing is created and the picture is the old one.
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
        path = fs::temp_directory_path() / ("stok_probe_test_" + std::to_string(counter++) + "_" +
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

RenderView viewOf(const TestScene &test, bool probes, std::span<const RenderReflectionProbe> list, DebugView debug = DebugView::None) {
    RenderView view{.clearColor = {0.0f, 0.0f, 0.0f, 1.0f}};
    const glm::mat4 viewProjection = cameraViewProjection(test.camera, static_cast<float>(WIDTH) / HEIGHT);
    std::memcpy(view.list.camera.viewProjection, &viewProjection[0][0], 16 * sizeof(float));
    std::copy(&test.camera.position[0], &test.camera.position[0] + 3, view.list.camera.position);
    view.list.draws = test.draws;
    view.list.lights = test.lights;
    view.list.reflectionProbes = list;
    view.environment.mode = EnvironmentMode::Sky;
    view.taa = false;
    view.reflectionProbes = probes;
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

TEST_CASE("Probes: no probes in the list gives the identical picture with the cvar on and off") {
    CleanRun clean;
    Scene scene;
    std::string error;
    TestScene test;
    REQUIRE_MESSAGE(buildTestScene(*scene.renderer, "probes", &test, &error), error);
    scene.renderer->renderFrame(viewOf(test, false, {}), true);
    const ImageRgba8 off = scene.capture();
    scene.renderer->renderFrame(viewOf(test, true, {}), true);
    const ImageRgba8 on = scene.capture();
    REQUIRE(off.valid());
    CHECK(maxDifference(off, on) == 0);
    const nlohmann::json counters = scene.stats();
    CHECK(counters["render.reflection_probes.bakes"] == 0);
    CHECK(counters["render.reflection_probes.bytes"] == 0); // nothing was created
    CHECK(counters["render.reflection_probes.active"] == 0);
}

TEST_CASE("Probes: the cvar off bakes nothing even with probes in the list") {
    CleanRun clean;
    Scene scene;
    std::string error;
    TestScene test;
    REQUIRE_MESSAGE(buildTestScene(*scene.renderer, "probes", &test, &error), error);
    scene.renderer->renderFrame(viewOf(test, false, test.reflectionProbes), true);
    const nlohmann::json counters = scene.stats();
    CHECK(counters["render.reflection_probes.bakes"] == 0);
    CHECK(counters["render.reflection_probes.bytes"] == 0);
    CHECK(counters["render.reflection_probes.active"] == 0);
}

TEST_CASE("Probes: baked once, again on a change or a request, and the wall shows in the lit picture") {
    CleanRun clean;
    Scene scene;
    std::string error;
    TestScene test;
    REQUIRE_MESSAGE(buildTestScene(*scene.renderer, "probes", &test, &error), error);
    REQUIRE(test.reflectionProbes.size() == 1);
    scene.renderer->renderFrame(viewOf(test, false, test.reflectionProbes), true);
    const ImageRgba8 without = scene.capture();
    scene.renderer->renderFrame(viewOf(test, true, test.reflectionProbes), true);
    const ImageRgba8 with = scene.capture();
    nlohmann::json counters = scene.stats();
    CHECK(counters["render.reflection_probes.bakes"] == 1);
    CHECK(counters["render.reflection_probes.inUse"] == 1);
    CHECK(counters["render.reflection_probes.active"] == 1);
    CHECK(counters["render.reflection_probes.bytes"].get<int64_t>() > 0);
    CHECK(counters["render.reflection_probes.bakeMs"].get<int64_t>() >= 0);
    // the metal spheres show the blue wall with the probe and the plain sky without it: the pictures differ a lot
    CHECK(maxDifference(without, with) > 40);
    // the same frame again: nothing changes, nothing is baked
    scene.renderer->renderFrame(viewOf(test, true, test.reflectionProbes), true);
    const ImageRgba8 again = scene.capture();
    CHECK(maxDifference(with, again) == 0);
    CHECK(scene.stats()["render.reflection_probes.bakes"] == 1);
    // a changed version bakes it again
    std::vector<RenderReflectionProbe> changed = test.reflectionProbes;
    changed[0].version = 7;
    scene.renderer->renderFrame(viewOf(test, true, changed), false);
    CHECK(scene.stats()["render.reflection_probes.bakes"] == 2);
    // so does a request, once
    scene.renderer->requestProbeBake(changed[0].id);
    scene.renderer->renderFrame(viewOf(test, true, changed), false);
    CHECK(scene.stats()["render.reflection_probes.bakes"] == 3);
    scene.renderer->renderFrame(viewOf(test, true, changed), false);
    CHECK(scene.stats()["render.reflection_probes.bakes"] == 3);
    // probeBakeAllowed = false holds a new probe back; the debug view turns the probes on without the cvar
    changed[0].id = 9;
    RenderView held = viewOf(test, true, changed);
    held.probeBakeAllowed = false;
    scene.renderer->renderFrame(held, false);
    CHECK(scene.stats()["render.reflection_probes.bakes"] == 3);
    CHECK(scene.stats()["render.reflection_probes.inUse"] == 0);
    scene.renderer->renderFrame(viewOf(test, false, changed, DebugView::Reflections), false);
    counters = scene.stats();
    CHECK(counters["render.reflection_probes.bakes"] == 4);
    CHECK(counters["render.reflection_probes.inUse"] == 1);
}

TEST_CASE("Probes: the baked cube map has the room's walls on the right faces") {
    CleanRun clean;
    Scene scene;
    std::string error;
    TestScene test;
    REQUIRE_MESSAGE(buildTestScene(*scene.renderer, "probes", &test, &error), error);
    scene.renderer->renderFrame(viewOf(test, true, test.reflectionProbes), false);
    std::vector<float> texels;
    uint32_t size = 0;
    REQUIRE_MESSAGE(scene.renderer->readProbeMap(0, 0, &texels, &size, &error), error);
    REQUIRE(size == 128);
    REQUIRE(texels.size() == static_cast<size_t>(6) * size * size * 4);
    auto texel = [&](uint32_t face, uint32_t x, uint32_t y) {
        const float *p = &texels[((static_cast<size_t>(face) * size + y) * size + x) * 4];
        return glm::vec3(p[0], p[1], p[2]);
    };
    // -X face (index 1): the blue wall in the middle, the orange back wall in the strip at its left edge (u grows with +z)
    const glm::vec3 middle = texel(1, size / 2, size / 2);
    CHECK(middle.z > 2.0f * middle.x);
    const glm::vec3 left = texel(1, 3, size / 2);
    CHECK(left.x > 2.0f * left.z);
    // -Z face (index 5): the orange wall in the middle, above the spheres
    const glm::vec3 back = texel(5, size / 2, 40);
    CHECK(back.x > 2.0f * back.z);
    // a rougher mip is a blur of it: still orange in the middle
    REQUIRE_MESSAGE(scene.renderer->readProbeMap(0, 3, &texels, &size, &error), error);
    REQUIRE(size == 16);
    const glm::vec3 blurred = texel(5, size / 2, 5);
    CHECK(blurred.x > 1.5f * blurred.z);
    CHECK_FALSE(scene.renderer->readProbeMap(MAX_REFLECTION_PROBES, 0, &texels, &size, &error));
}
