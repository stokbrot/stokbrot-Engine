#pragma once

#include "stok/core/export.hpp"
#include "stok/core/image.hpp"
#include "stok/gpu/gpu_device.hpp"

#include <cstdint>
#include <memory>
#include <string>

// The renderer facade: what the player, the editor and tests talk to. It owns the frame (GpuDevice begin/end), the
// offscreen colour target and the screenshot readback; no Vulkan type is visible here. Everything it draws goes into an
// offscreen image, which works without a window or swapchain (presentation is Task 2.5).
//
//   auto renderer = Renderer::create(device, {.width = 1280, .height = 720}, &error);
//   renderer->renderFrame({.clearColor = {0.1f, 0.2f, 0.4f, 1.0f}}, /*captureForReadback=*/true);
//   ImageRgba8 picture;
//   renderer->readLastCapture(&picture, &error);   // waits for the GPU
//   writePng("shot.png", picture, &error);

namespace stok {

class CVarRegistry;
class FrameStats;
class Vfs;

struct RendererConfig {
    uint32_t width = 1280; // size of the offscreen target in pixels
    uint32_t height = 720;
    // Where shaders (engine://shaders/<name>.spv) are read from and the pipeline cache (cache://pipeline_cache.bin) is loaded
    // from and saved to. Without it the renderer can only clear. Must outlive the renderer.
    Vfs *vfs = nullptr;
};

struct RenderView {
    // Linear RGBA. The target is sRGB, so the stored 8-bit values are the sRGB encoding of this colour:
    // (0.5, 0.5, 0.5) reads back as 188.
    float clearColor[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    // Task 2.6: the hard-coded triangle of shaders/triangle.slang (needs RendererConfig::vfs). Goes away with the first scene pass.
    bool drawTestTriangle = false;
};

class STOK_API Renderer {
  public:
    // nullptr and a readable message in `error` if the size is zero or too big for the device, a resource cannot be created, or
    // (with a vfs) a shader is missing or broken.
    // The device must outlive the renderer.
    static std::unique_ptr<Renderer> create(GpuDevice &device, const RendererConfig &config, std::string *error);
    ~Renderer(); // waits for the GPU to be idle, then frees the target and the readback buffer

    Renderer(const Renderer &) = delete;
    Renderer &operator=(const Renderer &) = delete;

    // Runs one GPU frame (beginFrame ... endFrame) that draws `view` into the target. With `captureForReadback` the target
    // is also copied to the readback buffer, replacing the previous capture. Main thread only.
    void renderFrame(const RenderView &view, bool captureForReadback);

    // The picture of the last frame rendered with captureForReadback, as the 8-bit sRGB RGBA a PNG holds. Waits until the
    // GPU is idle. False and a message if no frame was captured yet.
    bool readLastCapture(ImageRgba8 *out, std::string *error);

    uint32_t width() const;
    uint32_t height() const;
    int64_t framesRendered() const;
    int64_t capturesTaken() const; // readLastCapture calls that succeeded

    // Sets counters render.frames, render.width, render.height, render.captures, render.resizes, render.targetBytes, render.drawCalls.
    void reportStats(FrameStats &stats) const;

    struct Impl;

  private:
    explicit Renderer(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

// render.width and render.height (the offscreen target size the player uses, read at startup), render.clear_color
// (string "r g b" or "r g b a", linear) and render.test_triangle (bool). Safe to call twice.
STOK_API void registerRenderCVars(CVarRegistry &registry);
// Parses a render.clear_color value; false and a message in `error` when it is not 3 or 4 numbers in 0..1.
STOK_API bool parseClearColor(const std::string &text, float out[4], std::string *error);

} // namespace stok
