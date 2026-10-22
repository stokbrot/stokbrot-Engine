// Task 5.8: the post chain - tonemapper curves and exposure against CPU values, the auto exposure converging on middle grey, the bloom keeping
// the energy of its input, and unlit views staying untouched.
#include "stok/core/frame_stats.hpp"
#include "stok/core/image.hpp"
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
#include <cmath>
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
        path = fs::temp_directory_path() / ("stok_post_test_" + std::to_string(counter++) + "_" +
                                            std::to_string(fs::file_time_type::clock::now().time_since_epoch().count()));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

struct Rig {
    TempDir cache;
    Vfs vfs;
    std::unique_ptr<GpuDevice> device;
    std::unique_ptr<Renderer> renderer;
    MeshHandle farMesh; // a lit sphere far outside every frustum: it makes a frame "lit" and nothing else
    MeshDraw farDraw;
    uint32_t width, height;
    Rig(uint32_t w, uint32_t h) : width(w), height(h) {
        std::string error;
        REQUIRE_MESSAGE(vfs.mountFolder("engine", STOK_TEST_ENGINE_ASSETS, 0, false, &error), error);
        REQUIRE_MESSAGE(vfs.mountFolder("cache", cache.path, 0, true, &error), error);
        device = GpuDevice::create({}, &error);
        REQUIRE_MESSAGE(device != nullptr, error);
        renderer = Renderer::create(*device, {.width = w, .height = h, .vfs = &vfs}, &error);
        REQUIRE_MESSAGE(renderer != nullptr, error);
        farMesh = renderer->createMesh(makeUvSphere(0.5f, 16, 8), "far_sphere", &error);
        REQUIRE_MESSAGE(!farMesh.isNull(), error);
        farDraw.mesh = farMesh;
        farDraw.model[12] = 500.0f;
    }
    ImageRgba8 picture() {
        ImageRgba8 image;
        std::string error;
        REQUIRE_MESSAGE(renderer->readLastCapture(&image, &error), error);
        return image;
    }
    std::vector<float> hdr() {
        std::vector<float> rgba;
        std::string error;
        REQUIRE_MESSAGE(renderer->readLastHdrCapture(&rgba, &error), error);
        return rgba;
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

// ---- CPU references of the four tonemappers in shaders/post.slang ----

using vec3 = glm::dvec3;

vec3 neutral(vec3 c) {
    const double startCompression = 0.8 - 0.04;
    const double desaturation = 0.15;
    const double x = std::min(c.r, std::min(c.g, c.b));
    const double offset = x < 0.08 ? x - 6.25 * x * x : 0.04;
    c -= offset;
    const double peak = std::max(c.r, std::max(c.g, c.b));
    if (peak < startCompression) {
        return c;
    }
    const double d = 1.0 - startCompression;
    const double newPeak = 1.0 - d * d / (peak + d - startCompression);
    c *= newPeak / peak;
    const double g = 1.0 - 1.0 / (desaturation * (peak - newPeak) + 1.0);
    return glm::mix(c, vec3(newPeak), g);
}

vec3 tonemapCpu(vec3 c, Tonemap mode) {
    c = glm::max(c, vec3(0.0));
    switch (mode) {
    case Tonemap::Reinhard: return c / (1.0 + c);
    case Tonemap::Aces: return glm::clamp((c * (2.51 * c + 0.03)) / (c * (2.43 * c + 0.59) + 0.14), 0.0, 1.0);
    case Tonemap::Neutral: return glm::clamp(neutral(c), 0.0, 1.0);
    case Tonemap::None: return glm::clamp(c, 0.0, 1.0);
    }
    return c;
}

int encodeSrgb8(double linear) {
    linear = std::clamp(linear, 0.0, 1.0);
    const double encoded = linear <= 0.0031308 ? linear * 12.92 : 1.055 * std::pow(linear, 1.0 / 2.4) - 0.055;
    return static_cast<int>(std::lround(encoded * 255.0));
}

} // namespace

TEST_CASE("Post: every tonemapper and the manual exposure match the CPU curves on a uniform colour") {
    CleanRun clean;
    Rig rig(32, 32);
    const Tonemap modes[] = {Tonemap::None, Tonemap::Reinhard, Tonemap::Aces, Tonemap::Neutral};
    const char *names[] = {"none", "reinhard", "aces", "neutral"};
    const float evs[] = {0.0f, 1.0f, -2.0f};
    const glm::vec3 colors[] = {{0.02f, 0.01f, 0.005f}, {0.18f, 0.18f, 0.18f}, {0.5f, 0.25f, 0.1f}, {1.0f, 0.5f, 0.25f}, {2.0f, 0.4f, 0.1f}, {8.0f, 8.0f, 8.0f}, {50.0f, 5.0f, 0.5f}};
    int compared = 0;
    int worst = 0;
    for (int m = 0; m < 4; ++m) {
        for (const float ev : evs) {
            for (const glm::vec3 &color : colors) {
                RenderView view{.clearColor = {color.r, color.g, color.b, 1.0f}};
                view.list.draws = std::span<const MeshDraw>(&rig.farDraw, 1);
                view.post.enabled = true;
                view.post.tonemap = modes[m];
                view.post.exposureEv = ev;
                view.post.bloomStrength = 0.0f;
                rig.renderer->renderFrame(view, true);
                const ImageRgba8 picture = rig.picture();
                const uint8_t *pixel = picture.pixel(11, 17);
                const vec3 expected = tonemapCpu(vec3(color) * std::exp2(static_cast<double>(ev)), modes[m]);
                for (int c = 0; c < 3; ++c) {
                    const int want = encodeSrgb8(expected[c]);
                    worst = std::max(worst, std::abs(static_cast<int>(pixel[c]) - want));
                    CHECK_MESSAGE(std::abs(static_cast<int>(pixel[c]) - want) <= 2, names[m] << ", EV " << ev << ", colour (" << color.r << ", " << color.g << ", " << color.b << ") channel "
                                                                                    << c << ": GPU " << static_cast<int>(pixel[c]) << ", CPU " << want);
                }
                ++compared;
            }
        }
    }
    CHECK(compared == 4 * 3 * 7);
    CHECK(rig.stats()["render.post.active"].get<int64_t>() == 1);
    MESSAGE("compared " << compared << " colours; largest difference " << worst << " / 255");
}

TEST_CASE("Post: an unlit view is not touched by the post chain (clamp and sRGB encode, as the blit did)") {
    CleanRun clean;
    Rig rig(32, 32);
    RenderView view{.clearColor = {0.5f, 0.25f, 0.0f, 1.0f}}; // no draws: not lit
    view.post.enabled = true;
    view.post.tonemap = Tonemap::Aces;
    view.post.exposureEv = 3.0f;
    view.post.autoExposure = true;
    rig.renderer->renderFrame(view, true);
    const ImageRgba8 picture = rig.picture();
    const uint8_t *pixel = picture.pixel(5, 5);
    CHECK(pixel[0] == 188);
    CHECK(pixel[1] == 137);
    CHECK(pixel[2] == 0);
    CHECK(rig.stats()["render.post.active"].get<int64_t>() == 0);
    view.clearColor[0] = 3.0f; // above 1 is clamped
    rig.renderer->renderFrame(view, true);
    CHECK(rig.picture().pixel(5, 5)[0] == 255);
}

TEST_CASE("Post: the auto exposure converges on middle grey and the EV compensation moves it") {
    CleanRun clean;
    Rig rig(64, 64);
    constexpr float L = 0.045f; // 2 stops below middle grey... times 4: the exposure that maps it to 0.18 is 4
    RenderView view{.clearColor = {L, L, L, 1.0f}};
    view.list.draws = std::span<const MeshDraw>(&rig.farDraw, 1);
    view.post.enabled = true;
    view.post.tonemap = Tonemap::None;
    view.post.bloomStrength = 0.0f;
    view.post.autoExposure = true;
    view.post.deltaSeconds = 0.1f;
    view.post.adaptationSpeed = 2.0f;
    const double target = 0.18 / L;
    const double blend = 1.0 - std::exp(-0.1 * 2.0);
    std::vector<double> history;
    for (int frame = 0; frame < 40; ++frame) {
        rig.renderer->renderFrame(view, false);
        std::vector<float> value;
        uint32_t w = 0, h = 0;
        std::string error;
        REQUIRE_MESSAGE(rig.renderer->readPostImage(PostImage::Exposure, 0, &value, &w, &h, &error), error);
        REQUIRE(value.size() == 1);
        history.push_back(value[0]);
    }
    // the first frame starts from 1 and moves a fraction of the way to the target (the histogram bin centre is within 2.2 percent of the true value)
    const double expectedFirst = 1.0 + (target - 1.0) * blend;
    CHECK_MESSAGE(std::abs(history[0] - expectedFirst) / expectedFirst < 0.03, "first frame: " << history[0] << ", expected about " << expectedFirst);
    for (size_t i = 1; i < history.size(); ++i) {
        CHECK_MESSAGE(history[i] >= history[i - 1] * 0.999, "the exposure rises monotonically towards the target (frame " << i << ")");
    }
    CHECK_MESSAGE(std::abs(history.back() - target) / target < 0.03, "after 40 frames: " << history.back() << ", target " << target);
    MESSAGE("exposure: first " << history[0] << ", after 10 frames " << history[9] << ", after 40 frames " << history.back() << " (target " << target << ")");

    // the picture follows: tonemapper none, so the pixel is the clear colour times the exposure
    rig.renderer->renderFrame(view, true);
    const ImageRgba8 picture = rig.picture();
    CHECK_MESSAGE(std::abs(static_cast<int>(picture.pixel(10, 10)[0]) - encodeSrgb8(0.18)) <= 3, "the converged picture is middle grey: " << static_cast<int>(picture.pixel(10, 10)[0]));

    // +1 EV of compensation brightens the picture by a stop (the adapted exposure itself does not change)
    view.post.exposureEv = 1.0f;
    rig.renderer->renderFrame(view, true);
    CHECK_MESSAGE(std::abs(static_cast<int>(rig.picture().pixel(10, 10)[0]) - encodeSrgb8(0.36)) <= 3, "with +1 EV: " << static_cast<int>(rig.picture().pixel(10, 10)[0]));
    CHECK(rig.stats()["render.post.auto_exposure"].get<int64_t>() == 1);
}

TEST_CASE("Post: the bloom chain keeps the energy of its input and spreads it") {
    CleanRun clean;
    constexpr uint32_t SIZE = 256;
    Rig rig(SIZE, SIZE);
    std::string error;
    MaterialDesc desc; // white, rough
    desc.roughness = 1.0f;
    MeshDraw sphere;
    sphere.mesh = rig.renderer->createMesh(makeUvSphere(0.5f, 96, 48), "bloom_sphere", &error);
    REQUIRE_MESSAGE(!sphere.mesh.isNull(), error);
    sphere.material = rig.renderer->createMaterial(desc, "bloom_material", &error);
    REQUIRE_MESSAGE(!sphere.material.isNull(), error);
    Camera camera;
    camera.fovY = glm::radians(30.0f);
    camera.position = {0.0f, 0.0f, 6.0f};
    camera.target = {0.0f, 0.0f, 0.0f};
    const glm::mat4 viewProjection = cameraViewProjection(camera, 1.0f);
    RenderView view{.clearColor = {0.0f, 0.0f, 0.0f, 1.0f}};
    std::copy(&viewProjection[0][0], &viewProjection[0][0] + 16, view.list.camera.viewProjection);
    std::copy(&camera.position[0], &camera.position[0] + 3, view.list.camera.position);
    view.list.draws = std::span<const MeshDraw>(&sphere, 1);
    view.environment.mode = EnvironmentMode::Color; // a white sphere in a uniform environment of radiance 5 is 5 everywhere on the sphere (furnace)
    view.environment.color[0] = view.environment.color[1] = view.environment.color[2] = 5.0f;
    view.environment.showBackground = false;
    view.post.enabled = true;
    view.post.tonemap = Tonemap::None;
    view.post.bloomStrength = 0.5f;
    rig.renderer->renderFrame(view, true);
    const std::vector<float> hdr = rig.hdr();
    std::vector<float> bloom;
    uint32_t bloomWidth = 0, bloomHeight = 0;
    REQUIRE_MESSAGE(rig.renderer->readPostImage(PostImage::Bloom, 0, &bloom, &bloomWidth, &bloomHeight, &error), error);
    REQUIRE(bloomWidth == SIZE / 2);
    REQUIRE(bloomHeight == SIZE / 2);

    double inputEnergy = 0.0;
    for (size_t i = 0; i < hdr.size(); i += 4) {
        inputEnergy += hdr[i];
    }
    double bloomEnergy = 0.0;
    double bloomPeak = 0.0;
    for (size_t i = 0; i < bloom.size(); i += 4) {
        bloomEnergy += bloom[i] * 4.0; // a texel of the half-size image stands for 4 pixels
        bloomPeak = std::max<double>(bloomPeak, bloom[i]);
    }
    CHECK_MESSAGE(inputEnergy > 1000.0, "the sphere is in the picture: " << inputEnergy);
    CHECK_MESSAGE(std::abs(bloomEnergy - inputEnergy) / inputEnergy < 0.04, "bloom energy " << bloomEnergy << " vs input energy " << inputEnergy);
    MESSAGE("input energy " << inputEnergy << ", bloom energy " << bloomEnergy << " (" << 100.0 * (bloomEnergy / inputEnergy - 1.0) << " %), bloom peak " << bloomPeak);
    CHECK_MESSAGE(bloomPeak < 4.9, "the blur lowers the peak (sphere radiance 5): " << bloomPeak);
    // energy has left the sphere: a texel well outside its disc (radius about 40 pixels = 20 bloom texels) is lit, a corner much less
    const auto bloomAt = [&](uint32_t x, uint32_t y) { return bloom[(static_cast<size_t>(y) * bloomWidth + x) * 4]; };
    CHECK(bloomAt(64 + 28, 64) > 0.05f);
    CHECK(bloomAt(64 + 28, 64) > bloomAt(2, 2));
    // the picture: outside the disc the post chain brings glow where the plain frame is black
    const ImageRgba8 glow = rig.picture();
    CHECK(glow.pixel(128 + 56, 128)[0] > 0);
    CHECK(rig.hdr()[(128 * static_cast<size_t>(SIZE) + 128 + 56) * 4] == 0.0f); // the scene target itself is untouched
    const nlohmann::json counters = rig.stats();
    CHECK(counters["render.post.bloom_levels"].get<int64_t>() == 5);
}
