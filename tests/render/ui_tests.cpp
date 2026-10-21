// The Dear ImGui overlay (Task 2.12b) and the clean shutdown of renderer plus device (Task 2.13).
#include "stok/core/vfs.hpp"
#include "stok/gpu/gpu_device.hpp"
#include "stok/render/renderer.hpp"
#include "stok/render/test_scene.hpp"

#include <doctest/doctest.h>
#include <imgui.h>

#include <atomic>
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
        path = fs::temp_directory_path() / ("stok_ui_test_" + std::to_string(counter++) + "_" +
                                            std::to_string(fs::file_time_type::clock::now().time_since_epoch().count()));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

struct Setup {
    TempDir cache;
    Vfs vfs;
    std::unique_ptr<GpuDevice> device;
    std::unique_ptr<Renderer> renderer;
    explicit Setup(bool ui) {
        std::string error;
        REQUIRE_MESSAGE(vfs.mountFolder("engine", STOK_TEST_ENGINE_ASSETS, 0, false, &error), error);
        REQUIRE_MESSAGE(vfs.mountFolder("cache", cache.path, 0, true, &error), error);
        device = GpuDevice::create({}, &error);
        REQUIRE_MESSAGE(device != nullptr, error);
        renderer = Renderer::create(*device, {.width = 320, .height = 200, .vfs = &vfs, .ui = ui}, &error);
        REQUIRE_MESSAGE(renderer != nullptr, error);
    }
    ImageRgba8 frame(bool withWindow) {
        RenderView view{.clearColor = {0.0f, 0.0f, 0.0f, 1.0f}};
        if (withWindow) {
            view.ui = [] { drawUiTestWindow(); };
        }
        renderer->renderFrame(view, true);
        ImageRgba8 picture;
        std::string error;
        REQUIRE_MESSAGE(renderer->readLastCapture(&picture, &error), error);
        return picture;
    }
};

} // namespace

TEST_CASE("Ui: a window changes pixels, an empty overlay does not") {
    CleanRun clean;
    Setup setup(true);
    const ImageRgba8 empty = setup.frame(false);
    REQUIRE(empty.valid());
    CHECK(empty.pixel(20, 20)[0] == 0);
    CHECK(empty.pixel(20, 20)[1] == 0);
    CHECK(empty.pixel(20, 20)[2] == 0);
    setup.frame(true);
    const ImageRgba8 drawn = setup.frame(true);
    REQUIRE(drawn.valid());
    // the window background (dark blue-grey, theme) covers (20, 60); the corner far from the window stays the clear colour
    CHECK(drawn.pixel(20, 60)[2] > 10);
    CHECK(drawn.pixel(310, 195)[0] == 0);
    CHECK(drawn.pixel(310, 195)[2] == 0);
}

TEST_CASE("Ui: the overlay needs a virtual file system") {
    CleanRun clean;
    std::string error;
    auto device = GpuDevice::create({}, &error);
    REQUIRE_MESSAGE(device != nullptr, error);
    auto renderer = Renderer::create(*device, {.width = 64, .height = 48, .ui = true}, &error);
    CHECK(renderer == nullptr);
    CHECK(error.find("vfs") != std::string::npos);
}

TEST_CASE("Shutdown: renderer and device with the overlay, textures and frames in flight leave nothing behind") {
    CleanRun clean;
    for (int round = 0; round < 3; ++round) {
        Setup setup(true);
        for (int i = 0; i < 5; ++i) {
            setup.frame(true);
        }
        // destroyed with frames still in flight: the destructors wait for the GPU first
        setup.renderer->renderFrame({.ui = [] { drawUiTestWindow(); }}, false);
        setup.renderer.reset();
        CHECK(gpuLeakedResources() == clean.leaks); // the renderer released everything it owns
        setup.device.reset();
    }
}

TEST_CASE("Shutdown: a device that never rendered closes cleanly") {
    CleanRun clean;
    std::string error;
    auto device = GpuDevice::create({}, &error);
    REQUIRE_MESSAGE(device != nullptr, error);
    device.reset();
}
