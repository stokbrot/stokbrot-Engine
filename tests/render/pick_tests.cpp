// The entity id view (Task 6.5): every draw's pickId comes back from the 8-bit picture at the pixels it covers, so the editor can pick by
// reading one pixel. Real GPU; the shaders come from the build folder.
#include "stok/core/vfs.hpp"
#include "stok/gpu/gpu_device.hpp"
#include "stok/render/camera.hpp"
#include "stok/render/renderer.hpp"
#include "stok/render/test_scene.hpp"

#include <doctest/doctest.h>

#include <atomic>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>

namespace {

using namespace stok;
namespace fs = std::filesystem;

constexpr uint32_t WIDTH = 160;
constexpr uint32_t HEIGHT = 120;

uint32_t idAt(const ImageRgba8 &picture, uint32_t x, uint32_t y) {
    const uint8_t *p = picture.pixel(x, y);
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16);
}

glm::ivec2 pixelOf(const Camera &camera, const glm::vec3 &point) {
    const glm::vec4 clip = cameraViewProjection(camera, static_cast<float>(WIDTH) / static_cast<float>(HEIGHT)) * glm::vec4(point, 1.0f);
    const glm::vec3 ndc = glm::vec3(clip) / clip.w;
    return {static_cast<int>((ndc.x * 0.5f + 0.5f) * WIDTH), static_cast<int>((ndc.y * 0.5f + 0.5f) * HEIGHT)};
}

} // namespace

TEST_CASE("Entity id view: each cube's pick id is read back at the pixels it covers") {
    const GpuValidationCounts validation = gpuValidationCounts();
    {
        fs::path cache = fs::temp_directory_path() / ("stok_pick_test_" + std::to_string(fs::file_time_type::clock::now().time_since_epoch().count()));
        fs::create_directories(cache);
        Vfs vfs;
        std::string error;
        REQUIRE_MESSAGE(vfs.mountFolder("engine", STOK_TEST_ENGINE_ASSETS, 0, false, &error), error);
        REQUIRE_MESSAGE(vfs.mountFolder("cache", cache, 0, true, &error), error);
        auto device = GpuDevice::create({}, &error);
        REQUIRE_MESSAGE(device != nullptr, error);
        auto renderer = Renderer::create(*device, {.width = WIDTH, .height = HEIGHT, .vfs = &vfs}, &error);
        REQUIRE_MESSAGE(renderer != nullptr, error);
        const MeshHandle cube = renderer->createMesh(makeColorCube(), "pick cube", &error);
        REQUIRE_MESSAGE(!cube.isNull(), error);

        const float xs[] = {-2.0f, 0.0f, 2.0f};
        const uint32_t ids[] = {1u, 0x102u, 0xABCDEFu}; // one, two and three bytes
        MeshDraw draws[3];
        for (int i = 0; i < 3; ++i) {
            draws[i].mesh = cube;
            draws[i].model[12] = xs[i];
            draws[i].pickId = ids[i];
        }
        Camera camera;
        camera.position = {0.0f, 0.0f, 8.0f};
        camera.target = {0.0f, 0.0f, 0.0f};

        for (const bool offscreen : {false, true}) {
            CAPTURE(offscreen);
            RenderView view{.clearColor = {0.0f, 0.0f, 0.0f, 1.0f}, .debugView = DebugView::EntityId};
            view.offscreen = offscreen;
            const glm::mat4 viewProjection = cameraViewProjection(camera, static_cast<float>(WIDTH) / static_cast<float>(HEIGHT));
            std::memcpy(view.list.camera.viewProjection, &viewProjection[0][0], sizeof(view.list.camera.viewProjection));
            view.list.draws = draws;
            renderer->renderFrame(view, true);
            ImageRgba8 picture;
            REQUIRE_MESSAGE(renderer->readLastCapture(&picture, &error), error);
            for (int i = 0; i < 3; ++i) {
                const glm::ivec2 pixel = pixelOf(camera, {xs[i], 0.0f, 0.5f}); // the middle of the cube's front face
                CAPTURE(i);
                CAPTURE(pixel.x);
                CAPTURE(pixel.y);
                CHECK(idAt(picture, static_cast<uint32_t>(pixel.x), static_cast<uint32_t>(pixel.y)) == ids[i]);
            }
            CHECK(idAt(picture, 80, 5) == 0);               // above the cubes
            CHECK(idAt(picture, 0, HEIGHT - 1) == 0);       // a corner
            CHECK(idAt(picture, 40, 60) == 0);              // between the cubes
        }
        renderer.reset();
        std::error_code ignored;
        fs::remove_all(cache, ignored);
    }
    const GpuValidationCounts now = gpuValidationCounts();
    CHECK(now.errors == validation.errors);
    CHECK(now.warnings == validation.warnings);
}
