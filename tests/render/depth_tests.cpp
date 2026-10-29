// Depth buffer, reversed-Z and the camera conventions on the real GPU (Task 2.8): draw order must not matter, the faces towards the
// camera win, and the axes of the test scene end up where a right-handed Y-up world says. The shaders come from the build folder.
#include "stok/core/vfs.hpp"
#include "stok/gpu/gpu_device.hpp"
#include "stok/render/camera.hpp"
#include "stok/render/renderer.hpp"
#include "stok/render/test_scene.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <filesystem>
#include <memory>
#include <span>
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
        path = fs::temp_directory_path() / ("stok_depth_test_" + std::to_string(counter++) + "_" +
                                            std::to_string(fs::file_time_type::clock::now().time_since_epoch().count()));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

constexpr uint32_t WIDTH = 160;
constexpr uint32_t HEIGHT = 120;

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

    // The picture of `draws` seen by `camera`, on a black background.
    ImageRgba8 shoot(std::span<const MeshDraw> draws, const Camera &camera) {
        RenderView view{.clearColor = {0.0f, 0.0f, 0.0f, 1.0f}, .debugView = DebugView::BaseColor};
        const glm::mat4 viewProjection = cameraViewProjection(camera, static_cast<float>(WIDTH) / static_cast<float>(HEIGHT));
        std::memcpy(view.list.camera.viewProjection, &viewProjection[0][0], sizeof(view.list.camera.viewProjection));
        view.list.draws = draws;
        renderer->renderFrame(view, true);
        ImageRgba8 picture;
        std::string error;
        REQUIRE_MESSAGE(renderer->readLastCapture(&picture, &error), error);
        return picture;
    }
};

bool isBackground(const ImageRgba8 &picture, uint32_t x, uint32_t y) {
    const uint8_t *p = picture.pixel(x, y);
    return p[0] == 0 && p[1] == 0 && p[2] == 0;
}
bool samePixel(const ImageRgba8 &a, const ImageRgba8 &b, uint32_t x, uint32_t y) {
    return std::memcmp(a.pixel(x, y), b.pixel(x, y), 4) == 0;
}
bool isColor(const ImageRgba8 &picture, uint32_t x, uint32_t y, int r, int g, int b) {
    const uint8_t *p = picture.pixel(x, y);
    return p[0] == r && p[1] == g && p[2] == b;
}
// where the world point lands in the picture (row 0 = top): the projection already flips y for Vulkan
glm::ivec2 pixelOf(const Camera &camera, const glm::vec3 &point) {
    const glm::vec4 clip = cameraViewProjection(camera, static_cast<float>(WIDTH) / static_cast<float>(HEIGHT)) * glm::vec4(point, 1.0f);
    const glm::vec3 ndc = glm::vec3(clip) / clip.w;
    return {static_cast<int>((ndc.x * 0.5f + 0.5f) * WIDTH), static_cast<int>((ndc.y * 0.5f + 0.5f) * HEIGHT)};
}

} // namespace

TEST_CASE("Depth: overlapping cubes look the same in any draw order and the nearer one wins") {
    CleanRun clean;
    Scene scene;
    for (const char *name : {"overlap_a", "overlap_b"}) {
        CAPTURE(name);
        TestScene test;
        std::string error;
        REQUIRE_MESSAGE(buildTestScene(*scene.renderer, name, &test, &error), error);
        REQUIRE(test.draws.size() == 2);

        const ImageRgba8 both = scene.shoot(test.draws, test.camera);
        const MeshDraw reversed[] = {test.draws[1], test.draws[0]};
        const ImageRgba8 reversedBoth = scene.shoot(reversed, test.camera);
        const ImageRgba8 first = scene.shoot(std::span<const MeshDraw>(test.draws).first(1), test.camera);
        const ImageRgba8 second = scene.shoot(std::span<const MeshDraw>(test.draws).subspan(1), test.camera);
        const ImageRgba8 &nearer = test.draws[0].model[14] > test.draws[1].model[14] ? first : second; // model[14] = z translation

        int overlap = 0, onlyOne = 0;
        for (uint32_t y = 0; y < HEIGHT; ++y) {
            for (uint32_t x = 0; x < WIDTH; ++x) {
                CAPTURE(x);
                CAPTURE(y);
                CHECK(samePixel(both, reversedBoth, x, y)); // draw order does not matter
                const bool inFirst = !isBackground(first, x, y);
                const bool inSecond = !isBackground(second, x, y);
                if (inFirst && inSecond) {
                    ++overlap;
                    CHECK(samePixel(both, nearer, x, y)); // where they overlap the nearer cube is what we see
                } else if (inFirst || inSecond) {
                    ++onlyOne;
                    CHECK(samePixel(both, inFirst ? first : second, x, y)); // elsewhere the cube alone
                } else {
                    CHECK(isBackground(both, x, y));
                }
            }
        }
        CHECK_MESSAGE(overlap >= 300, "the cubes must overlap clearly on screen or the test proves nothing, got ", overlap, " pixels");
        CHECK(onlyOne >= 1000);
    }
}

TEST_CASE("Depth: only the faces turned towards the camera are drawn") {
    CleanRun clean;
    Scene scene;
    // cube faces: +X red, -X cyan, +Y green, -Y magenta, +Z blue, -Z yellow. overlap_a looks from +x, +y, +z, overlap_b from -x, +y, +z.
    struct Hidden {
        const char *scene;
        int colors[3][3];
    };
    const Hidden cases[] = {{"overlap_a", {{0, 255, 255}, {255, 0, 255}, {255, 255, 0}}},
                            {"overlap_b", {{255, 0, 0}, {255, 0, 255}, {255, 255, 0}}}};
    for (const Hidden &hidden : cases) {
        CAPTURE(hidden.scene);
        TestScene test;
        std::string error;
        REQUIRE_MESSAGE(buildTestScene(*scene.renderer, hidden.scene, &test, &error), error);
        const ImageRgba8 picture = scene.shoot(test.draws, test.camera);
        int visible = 0;
        for (uint32_t y = 0; y < HEIGHT; ++y) {
            for (uint32_t x = 0; x < WIDTH; ++x) {
                if (!isBackground(picture, x, y)) {
                    ++visible;
                }
                for (const auto &color : hidden.colors) {
                    CHECK_FALSE(isColor(picture, x, y, color[0], color[1], color[2]));
                }
            }
        }
        CHECK(visible > 1000); // both cubes are on screen
    }
}

TEST_CASE("Depth: the convention scene shows X to the right, Y up and Z towards the viewer") {
    CleanRun clean;
    Scene scene;
    TestScene test;
    std::string error;
    REQUIRE_MESSAGE(buildTestScene(*scene.renderer, "convention", &test, &error), error);
    const ImageRgba8 picture = scene.shoot(test.draws, test.camera);

    const glm::ivec2 origin = pixelOf(test.camera, {0.0f, 0.0f, 0.0f});
    const glm::ivec2 red = pixelOf(test.camera, {1.5f, 0.0f, 0.0f});
    const glm::ivec2 green = pixelOf(test.camera, {0.0f, 1.5f, 0.0f});
    const glm::ivec2 blue = pixelOf(test.camera, {0.0f, 0.0f, 1.5f});
    CAPTURE(origin.x);
    CAPTURE(origin.y);
    CHECK(red.x > origin.x);   // +X is to the right
    CHECK(green.y < origin.y); // +Y is up: a smaller row
    CHECK(blue.x < origin.x);  // the camera stands at +x and +z: +Z comes towards it, to the lower left
    CHECK(blue.y > origin.y);

    // the bars are where the maths says: a wrong y flip, handedness or winding would show another colour or the background
    CHECK(isColor(picture, red.x, red.y, 255, 0, 0));
    CHECK(isColor(picture, green.x, green.y, 0, 255, 0));
    CHECK(isColor(picture, blue.x, blue.y, 0, 0, 255));
    // and the picture is empty where no bar is: the mirror image of each tip (through the origin) is background
    CHECK(isBackground(picture, 2 * origin.x - red.x, 2 * origin.y - red.y));
    CHECK(isBackground(picture, 2 * origin.x - green.x, 2 * origin.y - green.y));
    CHECK(isBackground(picture, 2 * origin.x - blue.x, 2 * origin.y - blue.y));
    CHECK(isBackground(picture, 1, 1));
    CHECK(isBackground(picture, WIDTH - 2, HEIGHT - 2));
}

TEST_CASE("Depth: the depth buffer is a second render target that follows the target size") {
    CleanRun clean;
    Scene scene;
    CHECK(scene.device->memoryStats().count[static_cast<int>(GpuMemoryTag::RenderTarget)] == 25); // the 5 camera effect images (Task 13.2b), the grading LUT (Task 13.2a), the 3 GTAO images (Task 11.7), the velocity image (Task 11.1) and the 2 TAA histories (Task 11.2), the post chain bloom, histogram and exposure images (Task 5.8), colour + depth + HDR scene target + shadow map (Task 5.5) + shadow atlas (Task 5.6) + the 4 environment maps (Task 5.7) + the depth pyramid (Task 10.4)
    CHECK(scene.device->memoryStats().bytes[static_cast<int>(GpuMemoryTag::RenderTarget)] >=
          static_cast<int64_t>(WIDTH) * HEIGHT * 16);
    scene.renderer->renderFrame({}, false);
    scene.renderer->renderFrame({}, true);
    scene.renderer->renderFrame({}, false);
}
