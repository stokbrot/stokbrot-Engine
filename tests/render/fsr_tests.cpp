// Render scale and FSR 1 (Task 11.3): the scene renders smaller and is upscaled to the output (EASU without TAA, TAA otherwise), RCAS sharpens after
// the tonemap. A flat picture passes through EASU unchanged, RCAS at sharpness 0 is off and on a flat picture it changes nothing.
#include "stok/core/frame_stats.hpp"
#include "stok/core/image.hpp"
#include "stok/core/vfs.hpp"
#include "stok/gpu/gpu_device.hpp"
#include "stok/render/camera.hpp"
#include "stok/render/renderer.hpp"
#include "stok/render/test_scene.hpp"

#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <nlohmann/json.hpp>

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
        path = fs::temp_directory_path() / ("stok_fsr_test_" + std::to_string(counter++) + "_" +
                                            std::to_string(fs::file_time_type::clock::now().time_since_epoch().count()));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

struct Scene {
    TempDir cache;
    Vfs vfs;
    std::unique_ptr<GpuDevice> device;
    std::unique_ptr<Renderer> renderer;
    MeshHandle cube;
    MaterialHandle white;
    uint32_t width, height;
    Scene(uint32_t w, uint32_t h) : width(w), height(h) {
        std::string error;
        REQUIRE_MESSAGE(vfs.mountFolder("engine", STOK_TEST_ENGINE_ASSETS, 0, false, &error), error);
        REQUIRE_MESSAGE(vfs.mountFolder("cache", cache.path, 0, true, &error), error);
        device = GpuDevice::create({}, &error);
        REQUIRE_MESSAGE(device != nullptr, error);
        renderer = Renderer::create(*device, {.width = w, .height = h, .vfs = &vfs}, &error);
        REQUIRE_MESSAGE(renderer != nullptr, error);
        cube = renderer->createMesh(makeColorCube(), "fsr_test_cube", &error);
        REQUIRE_MESSAGE(!cube.isNull(), error);
        MaterialDesc desc;
        desc.roughness = 1.0f;
        white = renderer->createMaterial(desc, "fsr_test_white", &error);
        REQUIRE_MESSAGE(!white.isNull(), error);
    }
    RenderView view(std::span<const MeshDraw> draws) const {
        RenderView v;
        v.list.draws = draws;
        v.list.ambient[0] = v.list.ambient[1] = v.list.ambient[2] = 1.0f;
        v.post.enabled = true;
        v.post.tonemap = Tonemap::None;
        v.post.bloomStrength = 0.0f;
        return v;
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

void setMatrix(float *out, const glm::mat4 &m) { std::memcpy(out, &m[0][0], 16 * sizeof(float)); }

MeshDraw tiltedCube(const Scene &scene) {
    MeshDraw draw;
    draw.mesh = scene.cube;
    draw.material = scene.white;
    const glm::mat4 model = glm::rotate(glm::mat4(1.0f), glm::radians(30.0f), glm::vec3(0.0f, 0.0f, 1.0f));
    setMatrix(draw.model, model);
    setMatrix(draw.previousModel, model);
    return draw;
}

glm::mat4 orthoCamera() { return makeOrthographic(2.0f, 1.5f, 0.1f, 20.0f) * makeLookAt({0.0f, 0.0f, 5.0f}, {0.0f, 0.0f, 0.0f}); }

int maxDifference(const ImageRgba8 &a, const ImageRgba8 &b) {
    REQUIRE(a.pixels.size() == b.pixels.size());
    int worst = 0;
    for (size_t i = 0; i < a.pixels.size(); ++i) {
        worst = std::max(worst, std::abs(static_cast<int>(a.pixels[i]) - static_cast<int>(b.pixels[i])));
    }
    return worst;
}

} // namespace

TEST_CASE("RenderScale: half scale renders at half size and presents at full size") {
    CleanRun clean;
    Scene scene(64, 48);
    const MeshDraw draws[] = {tiltedCube(scene)};
    RenderView view = scene.view(draws);
    setMatrix(view.list.camera.viewProjection, orthoCamera());
    setMatrix(view.list.camera.previousViewProjection, orthoCamera());
    view.renderScale = 0.5f;
    for (int i = 0; i < 4; ++i) {
        scene.renderer->renderFrame(view, i == 3);
    }
    const ImageRgba8 image = scene.capture();
    CHECK(image.width == 64);
    CHECK(image.height == 48);
    const nlohmann::json stats = scene.stats();
    CHECK(stats["render.scale.internalWidth"].get<int64_t>() == 32);
    CHECK(stats["render.scale.internalHeight"].get<int64_t>() == 24);
    CHECK(stats["render.scale.permille"].get<int64_t>() == 500);
    CHECK(stats["render.fsr.easu"].get<int64_t>() == 1); // TAA is off: EASU upscales
    CHECK(stats["render.fsr.rcas"].get<int64_t>() == 1); // automatic sharpening
    CHECK(stats["render.scale.changes"].get<int64_t>() == 1);
    view.renderScale = 1.0f; // back to the full size
    scene.renderer->renderFrame(view, true);
    const nlohmann::json again = scene.stats();
    CHECK(again["render.scale.internalWidth"].get<int64_t>() == 64);
    CHECK(again["render.fsr.easu"].get<int64_t>() == 0);
    CHECK(again["render.fsr.rcas"].get<int64_t>() == 0);
}

TEST_CASE("RenderScale: EASU leaves a flat picture unchanged") {
    CleanRun clean;
    Scene scene(64, 48);
    RenderView view = scene.view({});
    scene.renderer->renderFrame(view, true);
    const ImageRgba8 full = scene.capture();
    view.renderScale = 0.5f;
    view.sharpness = 0.0f;
    for (int i = 0; i < 3; ++i) {
        scene.renderer->renderFrame(view, i == 2);
    }
    const ImageRgba8 upscaled = scene.capture();
    CHECK(scene.stats()["render.fsr.easu"].get<int64_t>() == 1);
    CHECK(maxDifference(full, upscaled) <= 1);
}

TEST_CASE("RenderScale: RCAS at sharpness 0 is off and on a flat picture it changes nothing") {
    CleanRun clean;
    Scene scene(64, 48);
    RenderView view = scene.view({});
    view.sharpness = 0.0f;
    scene.renderer->renderFrame(view, true);
    const ImageRgba8 off = scene.capture();
    CHECK(scene.stats()["render.fsr.rcas"].get<int64_t>() == 0);
    view.sharpness = 1.0f;
    scene.renderer->renderFrame(view, true);
    const ImageRgba8 on = scene.capture();
    CHECK(scene.stats()["render.fsr.rcas"].get<int64_t>() == 1);
    CHECK(maxDifference(off, on) <= 1);
}
