// Motion vectors and jitter (Task 11.1): the velocity view writes (0.5 + pixels / 16, 0.5 + pixels / 16, 0.5) into the scene target, so the
// readback gives the motion of every pixel in pixels. An orthographic camera makes the expected motion exact: a world shift of d metres is
// d / halfWidth * width / 2 pixels.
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
        path = fs::temp_directory_path() / ("stok_motion_test_" + std::to_string(counter++) + "_" +
                                            std::to_string(fs::file_time_type::clock::now().time_since_epoch().count()));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

constexpr uint32_t WIDTH = 64;
constexpr uint32_t HEIGHT = 48;
constexpr float HALF_WIDTH = 2.0f; // metres: one pixel is 4 / 64 m
constexpr float HALF_HEIGHT = 1.5f;

struct Scene {
    TempDir cache;
    Vfs vfs;
    std::unique_ptr<GpuDevice> device;
    std::unique_ptr<Renderer> renderer;
    MeshHandle cube;
    Scene() {
        std::string error;
        REQUIRE_MESSAGE(vfs.mountFolder("engine", STOK_TEST_ENGINE_ASSETS, 0, false, &error), error);
        REQUIRE_MESSAGE(vfs.mountFolder("cache", cache.path, 0, true, &error), error);
        device = GpuDevice::create({}, &error);
        REQUIRE_MESSAGE(device != nullptr, error);
        renderer = Renderer::create(*device, {.width = WIDTH, .height = HEIGHT, .vfs = &vfs}, &error);
        REQUIRE_MESSAGE(renderer != nullptr, error);
        cube = renderer->createMesh(makeColorCube(), "motion_test_cube", &error);
        REQUIRE_MESSAGE(!cube.isNull(), error);
    }
    // the motion in pixels (x, y per pixel, row 0 at the top) of a frame rendered with the velocity view
    std::vector<float> motion(RenderView view, int frames = 1) {
        view.debugView = DebugView::Velocity;
        for (int i = 0; i < frames; ++i) {
            renderer->renderFrame(view, i == frames - 1);
        }
        std::vector<float> rgba;
        std::string error;
        REQUIRE_MESSAGE(renderer->readLastHdrCapture(&rgba, &error), error);
        std::vector<float> pixels(static_cast<size_t>(WIDTH) * HEIGHT * 2);
        for (size_t i = 0; i < static_cast<size_t>(WIDTH) * HEIGHT; ++i) {
            pixels[i * 2] = (rgba[i * 4] - 0.5f) * 16.0f;
            pixels[i * 2 + 1] = (rgba[i * 4 + 1] - 0.5f) * 16.0f;
        }
        return pixels;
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

// looks down -Z from z = 5 through (x, 0); orthographic, so the motion does not depend on the depth
glm::mat4 orthoCamera(float x) {
    return makeOrthographic(HALF_WIDTH, HALF_HEIGHT, 0.1f, 20.0f) * makeLookAt({x, 0.0f, 5.0f}, {x, 0.0f, 0.0f});
}

void setMatrix(float *out, const glm::mat4 &m) { std::memcpy(out, &m[0][0], 16 * sizeof(float)); }

// a 1 m cube in the middle of a wall that fills the picture
std::vector<MeshDraw> wallAndCube(Scene &scene, const glm::vec3 &cubePosition, const glm::vec3 &cubePrevious) {
    MeshDraw wall;
    wall.mesh = scene.cube;
    setMatrix(wall.model, glm::scale(glm::translate(glm::mat4(1.0f), {0.0f, 0.0f, -2.0f}), {20.0f, 20.0f, 0.2f}));
    setMatrix(wall.previousModel, glm::scale(glm::translate(glm::mat4(1.0f), {0.0f, 0.0f, -2.0f}), {20.0f, 20.0f, 0.2f}));
    MeshDraw cube;
    cube.mesh = scene.cube;
    setMatrix(cube.model, glm::translate(glm::mat4(1.0f), cubePosition));
    setMatrix(cube.previousModel, glm::translate(glm::mat4(1.0f), cubePrevious));
    return {wall, cube};
}

const float &at(const std::vector<float> &motion, uint32_t x, uint32_t y, int axis) { return motion[(static_cast<size_t>(y) * WIDTH + x) * 2 + axis]; }

} // namespace

TEST_CASE("Motion: a still camera and still draws give zero motion everywhere, with and without jitter") {
    CleanRun clean;
    Scene scene;
    const std::vector<MeshDraw> draws = wallAndCube(scene, {0, 0, 0}, {0, 0, 0});
    RenderView view;
    view.list.draws = draws;
    setMatrix(view.list.camera.viewProjection, orthoCamera(0.0f));
    setMatrix(view.list.camera.previousViewProjection, orthoCamera(0.0f));
    for (const bool jitter : {false, true}) {
        CAPTURE(jitter);
        view.jitter = jitter;
        const std::vector<float> motion = scene.motion(view, 3);
        float worst = 0.0f;
        for (const float v : motion) {
            worst = std::max(worst, std::fabs(v));
        }
        CHECK(worst < 0.02f); // pixels
        const nlohmann::json stats = scene.stats();
        CHECK(stats["render.motion.active"].get<int64_t>() == 1);
        CHECK(stats["render.motion.objects"].get<int64_t>() == 0); // nothing moved by itself
        CHECK(stats["render.jitter.active"].get<int64_t>() == (jitter ? 1 : 0));
    }
}

TEST_CASE("Motion: a still perspective camera gives zero motion on near and far surfaces") {
    CleanRun clean;
    Scene scene;
    const std::vector<MeshDraw> draws = wallAndCube(scene, {0, 0, 0}, {0, 0, 0});
    RenderView view;
    view.list.draws = draws;
    const glm::mat4 camera = makePerspective(glm::radians(60.0f), 4.0f / 3.0f, 0.1f, 300.0f) * makeLookAt({0.5f, 0.3f, 4.0f}, {0.0f, 0.0f, 0.0f});
    setMatrix(view.list.camera.viewProjection, camera);
    setMatrix(view.list.camera.previousViewProjection, camera);
    const std::vector<float> motion = scene.motion(view, 2);
    float worst = 0.0f;
    for (const float v : motion) {
        worst = std::max(worst, std::fabs(v));
    }
    CHECK(worst < 0.02f);
}

TEST_CASE("Motion: a camera move and an object move give the expected pixel offsets") {
    CleanRun clean;
    Scene scene;
    // the camera moved 0.1 m to the right: the world moves 0.1 / 2 * 32 = 1.6 pixels to the left; the cube moved 0.2 m to the right itself
    const std::vector<MeshDraw> draws = wallAndCube(scene, {0.0f, 0.0f, 0.0f}, {-0.2f, 0.0f, 0.0f});
    RenderView view;
    view.list.draws = draws;
    setMatrix(view.list.camera.viewProjection, orthoCamera(0.1f));
    setMatrix(view.list.camera.previousViewProjection, orthoCamera(0.0f));
    for (const bool jitter : {false, true}) {
        CAPTURE(jitter);
        view.jitter = jitter;
        const std::vector<float> motion = scene.motion(view, 2);
        // the wall near the left edge, and the middle of the cube (it covers x 23..39 around the centre 31.2 after the camera move)
        CHECK(at(motion, 4, 24, 0) == doctest::Approx(-1.6f).epsilon(0.01));
        CHECK(std::fabs(at(motion, 4, 24, 1)) < 0.02f);
        CHECK(at(motion, 30, 24, 0) == doctest::Approx(1.6f).epsilon(0.01)); // (0.2 - 0.1) / 2 * 32
        CHECK(std::fabs(at(motion, 30, 24, 1)) < 0.02f);
        CHECK(scene.stats()["render.motion.objects"].get<int64_t>() == 1);
    }
}

TEST_CASE("Motion: off by default, the picture does not change with it, and the passes are timed") {
    CleanRun clean;
    Scene scene;
    const std::vector<MeshDraw> draws = wallAndCube(scene, {0.0f, 0.0f, 0.0f}, {-0.2f, 0.0f, 0.0f});
    RenderView view;
    view.list.draws = draws;
    setMatrix(view.list.camera.viewProjection, orthoCamera(0.1f));
    setMatrix(view.list.camera.previousViewProjection, orthoCamera(0.0f));
    std::string error;
    scene.renderer->renderFrame(view, true);
    std::vector<float> without;
    REQUIRE_MESSAGE(scene.renderer->readLastHdrCapture(&without, &error), error);
    CHECK(scene.stats()["render.motion.active"].get<int64_t>() == 0);
    view.motionVectors = true;
    for (int i = 0; i < 3; ++i) { // the pass times show up a frame or two later
        scene.renderer->renderFrame(view, true);
    }
    std::vector<float> with;
    REQUIRE_MESSAGE(scene.renderer->readLastHdrCapture(&with, &error), error);
    CHECK(with == without);
    const nlohmann::json stats = scene.stats();
    CHECK(stats["render.motion.active"].get<int64_t>() == 1);
    bool camera = false, objects = false;
    for (const GpuPassTime &pass : scene.device->passTimes()) {
        camera = camera || pass.name == "velocity";
        objects = objects || pass.name == "velocity_objects";
    }
    CHECK(camera);
    CHECK(objects);
}
