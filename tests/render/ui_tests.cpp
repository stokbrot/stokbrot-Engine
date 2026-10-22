// The Dear ImGui overlay (Task 2.12b) and the clean shutdown of renderer plus device (Task 2.13).
#include "stok/core/vfs.hpp"
#include "stok/gpu/gpu_device.hpp"
#include "stok/platform/input.hpp"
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

TEST_CASE("Ui input: pointer, click, key and modifiers reach ImGui through RenderView") {
    CleanRun clean;
    Setup setup(true); // a 320x200 target; the "window" below is 160 units wide, so the pointer is scaled by 2
    InputState input;
    int clicks = 0;
    int f5Presses = 0;
    bool hovered = false;
    bool ctrl = false;
    auto frame = [&] {
        RenderView view;
        view.uiInput = &input;
        view.uiWindowWidth = 160;
        view.ui = [&] {
            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(ImVec2(200, 100));
            ImGui::Begin("input test", nullptr, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize);
            ImGui::SetCursorPos(ImVec2(20, 30)); // the button covers x 20..120, y 30..70 in target pixels
            if (ImGui::Button("Click me", ImVec2(100, 40))) {
                ++clicks;
            }
            hovered = ImGui::IsItemHovered();
            if (ImGui::IsKeyPressed(ImGuiKey_F5, false)) {
                ++f5Presses;
            }
            ctrl = ImGui::GetIO().KeyCtrl;
            ImGui::End();
        };
        setup.renderer->renderFrame(view, false);
        input.endFrame();
    };
    auto send = [&](InputEvent event) { input.apply(event); };

    frame();
    CHECK_FALSE(hovered);
    send({.type = InputEventType::MouseMove, .hasPosition = true, .x = 90.0f, .y = 90.0f}); // outside the button
    frame();
    CHECK_FALSE(hovered);
    send({.type = InputEventType::MouseMove, .hasPosition = true, .x = 35.0f, .y = 25.0f}); // window units; (70, 50) in the target
    frame();
    CHECK(hovered);
    CHECK(clicks == 0);

    // a press and a release inside one frame is still one click (ImGui takes the two edges on consecutive frames)
    send({.type = InputEventType::MouseButtonDown, .mouseButton = MouseButton::Left});
    send({.type = InputEventType::MouseButtonUp, .mouseButton = MouseButton::Left});
    for (int i = 0; i < 3; ++i) {
        frame();
    }
    CHECK(clicks == 1);

    send({.type = InputEventType::KeyDown, .key = Key::F5});
    frame();
    CHECK(f5Presses == 1);
    frame(); // held: not pressed again
    CHECK(f5Presses == 1);
    send({.type = InputEventType::KeyUp, .key = Key::F5});
    frame();

    CHECK_FALSE(ctrl);
    send({.type = InputEventType::KeyDown, .key = Key::RightCtrl});
    frame();
    CHECK(ctrl);
    send({.type = InputEventType::KeyUp, .key = Key::RightCtrl});
    frame();
    CHECK_FALSE(ctrl);
}

TEST_CASE("Ui input: typed characters reach a text field") {
    CleanRun clean;
    Setup setup(true);
    InputState input;
    char buffer[32] = "";
    auto frame = [&] {
        RenderView view;
        view.uiInput = &input;
        view.ui = [&] {
            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(ImVec2(300, 100));
            ImGui::Begin("text test", nullptr, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize);
            ImGui::SetCursorPos(ImVec2(20, 30));
            ImGui::SetNextItemWidth(200.0f);
            ImGui::InputText("##field", buffer, sizeof(buffer));
            ImGui::End();
        };
        setup.renderer->renderFrame(view, false);
        input.endFrame();
    };
    frame();
    input.apply({.type = InputEventType::MouseMove, .hasPosition = true, .x = 60.0f, .y = 42.0f}); // inside the field
    frame();
    input.apply({.type = InputEventType::MouseButtonDown, .mouseButton = MouseButton::Left});
    input.apply({.type = InputEventType::MouseButtonUp, .mouseButton = MouseButton::Left});
    for (int i = 0; i < 3; ++i) {
        frame();
    }
    input.appendText("ab");
    input.appendText("\xC3\xA9"); // e acute
    frame();
    frame();
    CHECK(std::string(buffer) == "ab\xC3\xA9");
    CHECK(input.textInput().empty()); // endFrame() cleared what was typed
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
