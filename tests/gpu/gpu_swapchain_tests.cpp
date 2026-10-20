// Swapchain and presentation on the real GPU (Task 2.5). The windows here are real SDL windows with a Vulkan surface, but
// created hidden, so nothing appears on screen. The validation layer must stay quiet through resizes, minimize/restore and
// present mode changes (the stress test is the acceptance test of the task).
#include "stok/core/cvar.hpp"
#include "stok/core/frame_stats.hpp"
#include "stok/gpu/gpu_device.hpp"
#include "stok/platform/window.hpp"
#include "stok/render/renderer.hpp"

#include <SDL3/SDL.h>
#include <doctest/doctest.h>

#include <memory>
#include <random>
#include <string>

namespace {

using namespace stok;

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

// A hidden Vulkan window, the device that presents to it, and the renderer. Members are destroyed in reverse order, so the
// renderer goes first, then the device (and with it the surface), then the window.
struct Rig {
    std::unique_ptr<Window> window;
    std::unique_ptr<GpuDevice> device;
    std::unique_ptr<Renderer> renderer;

    // A hidden window cannot be minimized by the window system, so the minimize tests pass hidden = false: the window
    // flashes up for a moment and is minimized right away.
    explicit Rig(int width = 320, int height = 200, bool hidden = true) {
        std::string error;
        window = Window::create({.title = "stok swapchain test", .width = width, .height = height, .resizable = true, .vulkan = true, .hidden = hidden},
                                &error);
        REQUIRE_MESSAGE(window != nullptr, error);
        device = GpuDevice::create({.window = window.get()}, &error);
        REQUIRE_MESSAGE(device != nullptr, error);
        REQUIRE(device->hasSwapchain());
        renderer = Renderer::create(*device, {.width = 64, .height = 64}, &error);
        REQUIRE_MESSAGE(renderer != nullptr, error);
    }

    // Lets the window system deliver what the test just asked for (resize, minimize), then draws one frame.
    void frame(bool capture = false, float level = 0.25f) {
        SDL_SyncWindow(window->sdlWindow());
        Window::pollEvents();
        renderer->renderFrame({{level, 0.5f, 0.75f, 1.0f}}, capture);
    }

    void resize(int width, int height) { SDL_SetWindowSize(window->sdlWindow(), width, height); }

    void pixelSize(int *width, int *height) { SDL_GetWindowSizeInPixels(window->sdlWindow(), width, height); }
};

void runResizeStress(int frames, uint32_t seed) {
    CleanRun clean;
    Rig rig;
    std::mt19937 random(seed);
    std::uniform_int_distribution<int> size(16, 640);
    std::uniform_int_distribution<int> gap(1, 4);
    int nextChange = 0;
    for (int i = 0; i < frames; ++i) {
        if (i == nextChange) {
            rig.resize(size(random), size(random));
            nextChange = i + gap(random);
        }
        rig.frame();
    }
    // settle on a known size and check everything follows it, including a screenshot
    rig.resize(300, 180);
    rig.frame();
    rig.frame(true);
    int width = 0;
    int height = 0;
    rig.pixelSize(&width, &height);
    const GpuSwapchainInfo info = rig.device->swapchainInfo();
    CHECK(info.exists);
    CHECK(info.width == static_cast<uint32_t>(width));
    CHECK(info.height == static_cast<uint32_t>(height));
    CHECK(rig.renderer->width() == info.width);
    CHECK(rig.renderer->height() == info.height);
    CHECK(info.recreations > 0);
    CHECK(info.presented + info.skipped + info.outOfDate >= frames); // every frame was shown, skipped, or lost to a resize
    CHECK(info.presented > frames / 2);

    ImageRgba8 picture;
    std::string error;
    REQUIRE_MESSAGE(rig.renderer->readLastCapture(&picture, &error), error);
    CHECK(picture.width == info.width);
    CHECK(picture.height == info.height);
    CHECK(picture.pixel(0, 0)[3] == 255);
    CHECK(rig.renderer->framesRendered() == rig.device->framesSubmitted());
}

} // namespace

TEST_CASE("GpuSwapchain: frames are presented into a window and the swapchain has the window's size") {
    CleanRun clean;
    Rig rig(333, 211);
    for (int i = 0; i < 60; ++i) {
        rig.frame();
    }
    int width = 0;
    int height = 0;
    rig.pixelSize(&width, &height);
    const GpuSwapchainInfo info = rig.device->swapchainInfo();
    CHECK(info.exists);
    CHECK(info.width == static_cast<uint32_t>(width));
    CHECK(info.height == static_cast<uint32_t>(height));
    CHECK(info.imageCount >= 3);
    CHECK(info.presented == 60);
    CHECK(info.acquired == 60);
    CHECK(info.recreations == 0);
    CHECK(info.mode == GpuPresentMode::Fifo);
    CHECK(rig.renderer->width() == info.width); // the offscreen target follows the window
    CHECK(rig.renderer->height() == info.height);
}

TEST_CASE("GpuSwapchain: random window resizes, validation stays quiet") { runResizeStress(150, 1234); }

TEST_CASE("GpuSwapchain: 3000 frames of random window resizes (slow)" * doctest::test_suite("slow")) { runResizeStress(3000, 99); }

TEST_CASE("GpuSwapchain: a minimized window skips presenting and a restored one resumes") {
    CleanRun clean;
    Rig rig(320, 200, false);
    for (int i = 0; i < 5; ++i) {
        rig.frame();
    }
    const int64_t before = rig.device->swapchainInfo().presented;
    CHECK(before == 5);

    SDL_MinimizeWindow(rig.window->sdlWindow());
    for (int i = 0; i < 10; ++i) {
        rig.frame();
    }
    GpuSwapchainInfo minimized = rig.device->swapchainInfo();
    CHECK(rig.window->state().minimized);
    CHECK(minimized.skipped == 10);       // frames still ran, nothing was acquired
    CHECK(minimized.presented == before);
    CHECK_FALSE(minimized.exists);
    CHECK(rig.device->framesSubmitted() == 15);

    SDL_RestoreWindow(rig.window->sdlWindow());
    for (int i = 0; i < 10; ++i) {
        rig.frame();
    }
    const GpuSwapchainInfo restored = rig.device->swapchainInfo();
    CHECK_FALSE(rig.window->state().minimized);
    CHECK(restored.exists);
    CHECK(restored.presented >= before + 9); // the first frame after restoring may be lost to an out-of-date swapchain
    CHECK(restored.skipped == 10);
}

TEST_CASE("GpuSwapchain: minimize and restore mixed with resizes") {
    CleanRun clean;
    Rig rig(320, 200, false);
    std::mt19937 random(7);
    std::uniform_int_distribution<int> size(20, 500);
    for (int round = 0; round < 12; ++round) {
        rig.resize(size(random), size(random));
        rig.frame();
        SDL_MinimizeWindow(rig.window->sdlWindow());
        rig.frame();
        rig.resize(size(random), size(random)); // resizing while minimized
        rig.frame();
        SDL_RestoreWindow(rig.window->sdlWindow());
        rig.frame();
        rig.frame();
    }
    rig.frame();
    int width = 0;
    int height = 0;
    rig.pixelSize(&width, &height);
    const GpuSwapchainInfo info = rig.device->swapchainInfo();
    CHECK(info.exists);
    CHECK(info.width == static_cast<uint32_t>(width));
    CHECK(info.height == static_cast<uint32_t>(height));
    CHECK(rig.renderer->framesRendered() == rig.device->framesSubmitted());
}

TEST_CASE("GpuSwapchain: present modes can be changed while running and fall back to fifo") {
    CleanRun clean;
    Rig rig;
    rig.frame();
    int64_t recreations = rig.device->swapchainInfo().recreations;
    for (GpuPresentMode requested : {GpuPresentMode::Mailbox, GpuPresentMode::Immediate, GpuPresentMode::FifoRelaxed, GpuPresentMode::Fifo}) {
        rig.device->setPresentMode(requested);
        for (int i = 0; i < 5; ++i) {
            rig.frame();
        }
        const GpuSwapchainInfo info = rig.device->swapchainInfo();
        CAPTURE(gpuPresentModeName(requested));
        CAPTURE(gpuPresentModeName(info.mode));
        CHECK((info.mode == requested || info.mode == GpuPresentMode::Fifo)); // not supported here = fifo
        if (info.mode == requested || requested == GpuPresentMode::Fifo) {
            CHECK(info.recreations > recreations);
        }
        recreations = info.recreations;
    }
}

TEST_CASE("GpuSwapchain: present mode names round trip and the cvar rejects others") {
    for (GpuPresentMode mode : {GpuPresentMode::Fifo, GpuPresentMode::FifoRelaxed, GpuPresentMode::Mailbox, GpuPresentMode::Immediate}) {
        GpuPresentMode parsed = GpuPresentMode::Mailbox;
        if (mode == GpuPresentMode::Mailbox) {
            parsed = GpuPresentMode::Fifo;
        }
        CHECK(gpuPresentModeFromName(gpuPresentModeName(mode), &parsed));
        CHECK(parsed == mode);
    }
    CHECK_FALSE(gpuPresentModeFromName("vsync", nullptr));
    CVarRegistry registry;
    registerGpuCVars(registry);
    std::string error;
    CHECK(registry.setFromString("gpu.present_mode", "mailbox", CVarLayer::Runtime, &error));
    CHECK_FALSE(registry.setFromString("gpu.present_mode", "tearing", CVarLayer::Runtime, &error));
    CHECK(error.find("immediate") != std::string::npos);
}

TEST_CASE("GpuSwapchain: a window that is not a Vulkan window is refused with a reason") {
    CleanRun clean;
    std::string error;
    auto window = Window::create({.hidden = true}, &error); // no vulkan = true
    REQUIRE_MESSAGE(window != nullptr, error);
    CHECK(GpuDevice::create({.window = window.get()}, &error) == nullptr);
    CHECK(error.find("vulkan = true") != std::string::npos);

    CHECK(Window::create({.headless = true, .vulkan = true}, &error) == nullptr);
    CHECK(error.find("headless") != std::string::npos);
}

TEST_CASE("GpuSwapchain: a windowed device works after a headless one in the same process") {
    // vk-bootstrap caches instance function pointers from the first instance; surface functions must not be null.
    CleanRun clean;
    std::string error;
    { REQUIRE_MESSAGE(GpuDevice::create({}, &error) != nullptr, error); }
    Rig rig;
    rig.frame();
    CHECK(rig.device->swapchainInfo().presented == 1);
}

TEST_CASE("GpuSwapchain: without a window there is no swapchain and acquiring is harmless") {
    CleanRun clean;
    std::string error;
    auto device = GpuDevice::create({}, &error);
    REQUIRE_MESSAGE(device != nullptr, error);
    CHECK_FALSE(device->hasSwapchain());
    device->beginFrame();
    CHECK_FALSE(device->acquireSwapchainImage());
    device->endFrame();
    CHECK_FALSE(device->swapchainInfo().exists);
}
