// Draw owners and the view-model pass (Task 5.9): who sees which draw, and that hidden draws still cast their shadow.
#include "stok/core/frame_stats.hpp"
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
        path = fs::temp_directory_path() / ("stok_owner_test_" + std::to_string(counter++) + "_" +
                                            std::to_string(fs::file_time_type::clock::now().time_since_epoch().count()));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

constexpr uint32_t WIDTH = 160, HEIGHT = 90;

struct Rig {
    TempDir cache;
    Vfs vfs;
    std::unique_ptr<GpuDevice> device;
    std::unique_ptr<Renderer> renderer;
    TestScene scene;
    Rig(const std::string &name) {
        std::string error;
        REQUIRE_MESSAGE(vfs.mountFolder("engine", STOK_TEST_ENGINE_ASSETS, 0, false, &error), error);
        REQUIRE_MESSAGE(vfs.mountFolder("cache", cache.path, 0, true, &error), error);
        device = GpuDevice::create({}, &error);
        REQUIRE_MESSAGE(device != nullptr, error);
        renderer = Renderer::create(*device, {.width = WIDTH, .height = HEIGHT, .vfs = &vfs}, &error);
        REQUIRE_MESSAGE(renderer != nullptr, error);
        REQUIRE_MESSAGE(buildTestScene(*renderer, name, &scene, &error), error);
    }
    // Renders the scene as the view of `owner`; returns the HDR image and the stats
    std::vector<float> render(uint32_t owner, nlohmann::json *counters) {
        RenderView view{.clearColor = {0.02f, 0.03f, 0.05f, 1.0f}};
        const float aspect = static_cast<float>(WIDTH) / static_cast<float>(HEIGHT);
        const glm::mat4 viewProjection = cameraViewProjection(scene.camera, aspect);
        std::copy(&viewProjection[0][0], &viewProjection[0][0] + 16, view.list.camera.viewProjection);
        Camera viewModelCamera = scene.camera;
        if (scene.viewModelFovY > 0.0f) {
            viewModelCamera.fovY = scene.viewModelFovY;
        }
        const glm::mat4 viewModel = cameraViewProjection(viewModelCamera, aspect);
        std::copy(&viewModel[0][0], &viewModel[0][0] + 16, view.list.viewModel.viewProjection);
        std::copy(&scene.camera.position[0], &scene.camera.position[0] + 3, view.list.camera.position);
        view.list.draws = scene.draws;
        view.list.lights = scene.lights;
        std::copy(scene.ambient, scene.ambient + 3, view.list.ambient);
        view.list.owner = owner;
        for (int frame = 0; frame < 2; ++frame) {
            renderer->renderFrame(view, frame == 1);
        }
        std::vector<float> rgba;
        std::string error;
        REQUIRE_MESSAGE(renderer->readLastHdrCapture(&rgba, &error), error);
        FrameStats stats;
        renderer->reportStats(stats);
        const fs::path file = cache.path / "stats.json";
        REQUIRE_MESSAGE(stats.writeJson(file, &error), error);
        std::ifstream in(file);
        *counters = nlohmann::json::parse(in)["counters"];
        return rgba;
    }
};

} // namespace

TEST_CASE("Owner: an owner-only draw is drawn by the view-model pass of its owner and by no other view") {
    CleanRun clean;
    Rig rig("viewmodel");
    nlohmann::json owned, other, none;
    const std::vector<float> ownedImage = rig.render(1, &owned);
    const std::vector<float> otherImage = rig.render(2, &other);
    const std::vector<float> noneImage = rig.render(0, &none);
    CHECK(owned["render.viewmodel.draws"].get<int64_t>() == 1);
    CHECK(other["render.viewmodel.draws"].get<int64_t>() == 0);
    CHECK(none["render.viewmodel.draws"].get<int64_t>() == 0);
    CHECK(ownedImage != otherImage);
    CHECK(otherImage == noneImage); // a view that is nobody's sees neither the arms nor anything else of theirs
}

TEST_CASE("Owner: the view-model draw is never clipped by the wall it reaches through") {
    CleanRun clean;
    Rig rig("viewmodel");
    nlohmann::json counters;
    const std::vector<float> image = rig.render(1, &counters);
    // the bar is orange (red > blue), the wall grey; the bar's tip reaches through the wall to the lower right of the picture: count its pixels
    int64_t orange = 0;
    for (size_t i = 0; i + 3 < image.size(); i += 4) {
        orange += (image[i] > 2.0f * image[i + 2] && image[i] > 0.01f) ? 1 : 0;
    }
    CHECK_MESSAGE(orange > 400, "bar pixels: ", orange);
}

TEST_CASE("Owner: a draw hidden from its owner is not drawn there but still casts its shadow") {
    CleanRun clean;
    Rig rig("hidden_owner");
    nlohmann::json owner, other;
    const std::vector<float> ownerImage = rig.render(1, &owner);
    const std::vector<float> otherImage = rig.render(2, &other);
    CHECK(owner["render.draws.opaque"].get<int64_t>() == 2); // ground and sphere; the body is hidden
    CHECK(other["render.draws.opaque"].get<int64_t>() == 3);
    CHECK(owner["render.shadow.draws"].get<int64_t>() == 12); // 3 casters in 4 cascades, the hidden body included
    CHECK(other["render.shadow.draws"].get<int64_t>() == 12);
    CHECK(ownerImage != otherImage);
}
