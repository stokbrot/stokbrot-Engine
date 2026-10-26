// Temporal anti-aliasing (Task 11.2): a still picture converges towards a supersampled one, a moving object leaves no trail, the history resets,
// and it is off by default. readLastHdrCapture returns the TAA result. The scenes are unlit-looking: no lights, an ambient of 1, so a surface's
// value is its base colour and the background is the clear colour.
#include "stok/core/frame_stats.hpp"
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
        path = fs::temp_directory_path() / ("stok_taa_test_" + std::to_string(counter++) + "_" +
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
        cube = renderer->createMesh(makeColorCube(), "taa_test_cube", &error);
        REQUIRE_MESSAGE(!cube.isNull(), error);
        MaterialDesc desc; // white, rough, not metallic
        desc.roughness = 1.0f;
        white = renderer->createMaterial(desc, "taa_test_white", &error);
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
    // the red channel of the last captured frame (row 0 at the top)
    std::vector<float> red() {
        std::vector<float> rgba;
        std::string error;
        REQUIRE_MESSAGE(renderer->readLastHdrCapture(&rgba, &error), error);
        std::vector<float> out(static_cast<size_t>(width) * height);
        for (size_t i = 0; i < out.size(); ++i) {
            out[i] = rgba[i * 4];
        }
        return out;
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

// a white cube turned 30 degrees around the view axis (its edges cross the pixel grid at every phase), seen by an orthographic camera
MeshDraw tiltedCube(const Scene &scene, float x) {
    MeshDraw draw;
    draw.mesh = scene.cube;
    draw.material = scene.white;
    const glm::mat4 model = glm::rotate(glm::translate(glm::mat4(1.0f), {x, 0.0f, 0.0f}), glm::radians(30.0f), glm::vec3(0.0f, 0.0f, 1.0f));
    setMatrix(draw.model, model);
    setMatrix(draw.previousModel, model);
    return draw;
}

glm::mat4 orthoCamera() { return makeOrthographic(2.0f, 1.5f, 0.1f, 20.0f) * makeLookAt({0.0f, 0.0f, 5.0f}, {0.0f, 0.0f, 0.0f}); }

} // namespace

TEST_CASE("Taa: a still picture converges towards the supersampled one") {
    CleanRun clean;
    constexpr uint32_t W = 64, H = 48, SS = 4;
    std::vector<float> reference(W * H, 0.0f);
    {
        Scene big(W * SS, H * SS); // the reference: 16 samples per pixel, box filtered
        const MeshDraw draws[] = {tiltedCube(big, 0.0f)};
        RenderView view = big.view(draws);
        setMatrix(view.list.camera.viewProjection, orthoCamera());
        setMatrix(view.list.camera.previousViewProjection, orthoCamera());
        big.renderer->renderFrame(view, true);
        const std::vector<float> red = big.red();
        for (uint32_t y = 0; y < H * SS; ++y) {
            for (uint32_t x = 0; x < W * SS; ++x) {
                reference[(y / SS) * W + x / SS] += red[y * W * SS + x] / (SS * SS);
            }
        }
    }
    Scene scene(W, H);
    const MeshDraw draws[] = {tiltedCube(scene, 0.0f)};
    RenderView view = scene.view(draws);
    setMatrix(view.list.camera.viewProjection, orthoCamera());
    setMatrix(view.list.camera.previousViewProjection, orthoCamera());
    scene.renderer->renderFrame(view, true);
    const std::vector<float> aliased = scene.red();
    view.taa = true;
    for (int i = 0; i < 48; ++i) {
        scene.renderer->renderFrame(view, i == 47);
    }
    const std::vector<float> resolved = scene.red();
    double aliasedError = 0.0, resolvedError = 0.0;
    for (size_t i = 0; i < reference.size(); ++i) {
        aliasedError += std::fabs(aliased[i] - reference[i]);
        resolvedError += std::fabs(resolved[i] - reference[i]);
    }
    INFO("mean error without TAA " << aliasedError / reference.size() << ", with TAA " << resolvedError / reference.size());
    CHECK(aliasedError > 0.0);
    CHECK(resolvedError < 0.5 * aliasedError); // at least twice as close to the supersampled picture
    const nlohmann::json stats = scene.stats();
    CHECK(stats["render.taa.active"].get<int64_t>() == 1);
    CHECK(stats["render.taa.frames"].get<int64_t>() == 48);
    CHECK(stats["render.taa.resets"].get<int64_t>() == 1); // only the first TAA frame starts without history
    CHECK(stats["render.motion.active"].get<int64_t>() == 1);
    CHECK(stats["render.jitter.active"].get<int64_t>() == 1);
}

TEST_CASE("Taa: a moving cube leaves no trail behind it") {
    CleanRun clean;
    constexpr uint32_t W = 64, H = 48;
    Scene scene(W, H);
    RenderView view = scene.view({});
    setMatrix(view.list.camera.viewProjection, orthoCamera());
    setMatrix(view.list.camera.previousViewProjection, orthoCamera());
    view.taa = true;
    // 2 pixels (0.125 m) to the right per frame for 20 frames: from x = -1.5 m to x = 1.0 m
    MeshDraw draw;
    for (int frame = 0; frame <= 20; ++frame) {
        draw = tiltedCube(scene, -1.5f + 0.125f * static_cast<float>(frame));
        const MeshDraw previous = tiltedCube(scene, -1.5f + 0.125f * static_cast<float>(std::max(frame - 1, 0)));
        std::memcpy(draw.previousModel, previous.model, sizeof(draw.previousModel));
        view.list.draws = std::span<const MeshDraw>(&draw, 1);
        scene.renderer->renderFrame(view, frame == 20);
    }
    const std::vector<float> red = scene.red();
    // the cube (centre x = 1.0 m = pixel 48, half diagonal 0.68 m = 11 pixels) covers about x 37..59; left of x 34 there is only background
    float worstTrail = 0.0f;
    for (uint32_t y = 0; y < H; ++y) {
        for (uint32_t x = 0; x < 34; ++x) {
            worstTrail = std::max(worstTrail, red[y * W + x]);
        }
    }
    CHECK(worstTrail < 0.05f);
    CHECK(red[24 * W + 48] > 0.9f); // the cube itself is solid
    CHECK(scene.stats()["render.motion.objects"].get<int64_t>() == 1);
}

TEST_CASE("Taa: off by default, a reset starts a new history, and debug views turn it off") {
    CleanRun clean;
    Scene scene(64, 48);
    const MeshDraw draws[] = {tiltedCube(scene, 0.0f)};
    RenderView view = scene.view(draws);
    setMatrix(view.list.camera.viewProjection, orthoCamera());
    setMatrix(view.list.camera.previousViewProjection, orthoCamera());
    scene.renderer->renderFrame(view, false);
    CHECK(scene.stats()["render.taa.active"].get<int64_t>() == 0);
    CHECK(scene.stats()["render.jitter.active"].get<int64_t>() == 0);
    view.taa = true;
    scene.renderer->renderFrame(view, false);
    scene.renderer->renderFrame(view, false);
    view.resetHistory = true;
    scene.renderer->renderFrame(view, false);
    view.resetHistory = false;
    scene.renderer->renderFrame(view, false);
    CHECK(scene.stats()["render.taa.resets"].get<int64_t>() == 2);
    view.debugView = DebugView::Roughness;
    scene.renderer->renderFrame(view, false);
    CHECK(scene.stats()["render.taa.active"].get<int64_t>() == 0);
    view.debugView = DebugView::None;
    scene.renderer->renderFrame(view, false); // a new history after the gap
    CHECK(scene.stats()["render.taa.resets"].get<int64_t>() == 3);
    view.debugView = DebugView::TaaRejection;
    scene.renderer->renderFrame(view, true);
    CHECK(scene.stats()["render.taa.active"].get<int64_t>() == 1);
}

TEST_CASE("Taa: a flat picture passes through unchanged") {
    CleanRun clean;
    Scene scene(16, 16);
    RenderView view;
    view.clearColor[0] = 0.5f;
    view.clearColor[1] = 0.25f;
    view.clearColor[2] = 0.0f;
    view.taa = true;
    for (int i = 0; i < 3; ++i) {
        scene.renderer->renderFrame(view, i == 2);
    }
    std::vector<float> rgba;
    std::string error;
    REQUIRE_MESSAGE(scene.renderer->readLastHdrCapture(&rgba, &error), error);
    CHECK(rgba[0] == 0.5f);
    CHECK(rgba[1] == 0.25f);
    CHECK(rgba[2] == 0.0f);
}
