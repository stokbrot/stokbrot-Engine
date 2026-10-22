// Debug lines (Task 7.2) through the real renderer: colours, depth test and overlay, read back from the 8-bit target. The shaders
// come from the build folder (STOK_TEST_ENGINE_ASSETS).
#include "stok/core/debug_draw.hpp"
#include "stok/core/vfs.hpp"
#include "stok/gpu/gpu_device.hpp"
#include "stok/render/renderer.hpp"
#include "stok/render/test_scene.hpp"

#include <doctest/doctest.h>
#include <glm/gtc/type_ptr.hpp>

#include <atomic>
#include <cmath>
#include <filesystem>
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
        path = fs::temp_directory_path() / ("stok_debug_lines_test_" + std::to_string(counter++) + "_" +
                                            std::to_string(fs::file_time_type::clock::now().time_since_epoch().count()));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

constexpr uint32_t WIDTH = 128, HEIGHT = 96;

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
};

// where a world point lands in the 8-bit target (pixel units, row 0 at the top)
glm::vec2 project(const RenderView &view, const glm::vec3 &p) {
    const glm::vec4 clip = glm::make_mat4(view.list.camera.viewProjection) * glm::vec4(p, 1.0f);
    return {(clip.x / clip.w * 0.5f + 0.5f) * WIDTH, (clip.y / clip.w * 0.5f + 0.5f) * HEIGHT};
}

// the number of pixels within `radius` of `at` that are close to (r, g, b)
int countNear(const ImageRgba8 &picture, glm::vec2 at, int radius, int r, int g, int b) {
    int count = 0;
    for (int dy = -radius; dy <= radius; ++dy) {
        for (int dx = -radius; dx <= radius; ++dx) {
            const int x = static_cast<int>(at.x) + dx, y = static_cast<int>(at.y) + dy;
            if (x < 0 || y < 0 || x >= static_cast<int>(WIDTH) || y >= static_cast<int>(HEIGHT)) {
                continue;
            }
            const uint8_t *p = picture.pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(y));
            if (std::abs(p[0] - r) <= 3 && std::abs(p[1] - g) <= 3 && std::abs(p[2] - b) <= 3) {
                ++count;
            }
        }
    }
    return count;
}

} // namespace

TEST_CASE("DebugLines: a line is drawn in the colour given and nothing else changes") {
    CleanRun clean;
    Scene scene;
    DebugDraw draw;
    draw.line({-1.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 1.0f, 1.0f});
    RenderView view{.clearColor = {0.0f, 0.0f, 0.0f, 1.0f}, .debugView = DebugView::BaseColor};
    makeTestCubeViewProjection(static_cast<float>(WIDTH) / HEIGHT, view.list.camera.viewProjection);
    view.debugLines = draw.depthTested();
    scene.renderer->renderFrame(view, true);
    std::string error;
    ImageRgba8 picture;
    REQUIRE_MESSAGE(scene.renderer->readLastCapture(&picture, &error), error);

    const glm::vec2 a = project(view, {-1, 0, 0}), b = project(view, {1, 0, 0});
    CHECK(countNear(picture, (a + b) * 0.5f, 1, 255, 0, 255) >= 1);
    // every pixel is the clear colour or magenta, and the line is about as long as its projection
    int magenta = 0, other = 0;
    for (uint32_t y = 0; y < HEIGHT; ++y) {
        for (uint32_t x = 0; x < WIDTH; ++x) {
            const uint8_t *p = picture.pixel(x, y);
            if (p[0] == 0 && p[1] == 0 && p[2] == 0) {
                continue;
            }
            if (p[0] > 250 && p[1] < 5 && p[2] > 250) {
                ++magenta;
            } else {
                ++other;
            }
        }
    }
    CHECK(other == 0);
    CHECK(magenta >= static_cast<int>(glm::length(b - a) * 0.7f));
    CHECK(magenta <= static_cast<int>(glm::length(b - a) * 1.5f) + 2);
}

TEST_CASE("DebugLines: geometry hides a depth-tested line and an overlay line is drawn on top") {
    CleanRun clean;
    Scene scene;
    std::string error;
    const MeshHandle cube = scene.renderer->createMesh(makeColorCube(), "cube", &error);
    REQUIRE_MESSAGE(!cube.isNull(), error);
    const MeshDraw draws[] = {{.mesh = cube, .axisColors = true}};

    DebugDraw draw;
    // through the middle of the cube (half size 0.5), along its vertical axis: inside, so the faces in front hide it
    draw.line({0.0f, -0.4f, 0.0f}, {0.0f, 0.4f, 0.0f}, {1.0f, 0.0f, 1.0f, 1.0f});
    RenderView view{.clearColor = {0.0f, 0.0f, 0.0f, 1.0f}, .debugView = DebugView::BaseColor};
    makeTestCubeViewProjection(static_cast<float>(WIDTH) / HEIGHT, view.list.camera.viewProjection);
    view.list.draws = draws;
    const glm::vec2 middle = project(view, {0, 0, 0});

    ImageRgba8 picture;
    view.debugLines = draw.depthTested();
    scene.renderer->renderFrame(view, true);
    REQUIRE_MESSAGE(scene.renderer->readLastCapture(&picture, &error), error);
    CHECK(countNear(picture, middle, 12, 255, 0, 255) == 0);

    DebugDraw top;
    top.line({0.0f, -0.4f, 0.0f}, {0.0f, 0.4f, 0.0f}, {1.0f, 0.0f, 1.0f, 1.0f}, 0.0f, DebugDepth::Always);
    view.debugLines = {};
    view.debugLinesOverlay = top.overlay();
    scene.renderer->renderFrame(view, true);
    REQUIRE_MESSAGE(scene.renderer->readLastCapture(&picture, &error), error);
    CHECK(countNear(picture, middle, 12, 255, 0, 255) >= 5);

    // a line outside the cube is visible in the depth-tested set too, and an odd trailing vertex is ignored
    DebugDraw outside;
    outside.line({-1.5f, 0.0f, 0.0f}, {-1.2f, 0.0f, 0.0f}, {1.0f, 0.0f, 1.0f, 1.0f});
    std::vector<DebugVertex> odd(outside.depthTested().begin(), outside.depthTested().end());
    odd.push_back(odd.front());
    view.debugLines = odd;
    view.debugLinesOverlay = {};
    scene.renderer->renderFrame(view, true);
    REQUIRE_MESSAGE(scene.renderer->readLastCapture(&picture, &error), error);
    CHECK(countNear(picture, (project(view, {-1.5f, 0, 0}) + project(view, {-1.2f, 0, 0})) * 0.5f, 2, 255, 0, 255) >= 1);
}

TEST_CASE("DebugLines: the entity id view does not draw lines") {
    CleanRun clean;
    Scene scene;
    DebugDraw draw;
    draw.line({-1.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 1.0f, 1.0f});
    RenderView view{.clearColor = {0.0f, 0.0f, 0.0f, 1.0f}, .debugView = DebugView::EntityId};
    makeTestCubeViewProjection(static_cast<float>(WIDTH) / HEIGHT, view.list.camera.viewProjection);
    view.debugLines = draw.depthTested();
    view.offscreen = true;
    scene.renderer->renderFrame(view, true);
    std::string error;
    ImageRgba8 picture;
    REQUIRE_MESSAGE(scene.renderer->readLastCapture(&picture, &error), error);
    CHECK(countNear(picture, project(view, {0, 0, 0}), 3, 255, 0, 255) == 0);
}
