// The depth pre-pass (Task 5.3): the image does not depend on it, it shades each pixel once, and it shows up in the stats.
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
        path = fs::temp_directory_path() / ("stok_prepass_test_" + std::to_string(counter++) + "_" +
                                            std::to_string(fs::file_time_type::clock::now().time_since_epoch().count()));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

struct Scene {
    TempDir cache;
    Vfs vfs;
    std::unique_ptr<GpuDevice> device;
    std::unique_ptr<Renderer> renderer;
    uint32_t width, height;
    Scene(uint32_t w, uint32_t h) : width(w), height(h) {
        std::string error;
        REQUIRE_MESSAGE(vfs.mountFolder("engine", STOK_TEST_ENGINE_ASSETS, 0, false, &error), error);
        REQUIRE_MESSAGE(vfs.mountFolder("cache", cache.path, 0, true, &error), error);
        device = GpuDevice::create({}, &error);
        REQUIRE_MESSAGE(device != nullptr, error);
        renderer = Renderer::create(*device, {.width = w, .height = h, .vfs = &vfs}, &error);
        REQUIRE_MESSAGE(renderer != nullptr, error);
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

RenderView viewOf(const Camera &camera, uint32_t width, uint32_t height, const std::vector<MeshDraw> &draws, const std::vector<RenderLight> &lights) {
    RenderView view{.clearColor = {0.02f, 0.03f, 0.05f, 1.0f}};
    const glm::mat4 viewProjection = cameraViewProjection(camera, static_cast<float>(width) / static_cast<float>(height));
    std::copy(&viewProjection[0][0], &viewProjection[0][0] + 16, view.list.camera.viewProjection);
    std::copy(&camera.position[0], &camera.position[0] + 3, view.list.camera.position);
    view.list.draws = draws;
    view.list.lights = lights;
    view.list.ambient[0] = view.list.ambient[1] = view.list.ambient[2] = 0.05f;
    return view;
}

// A 2 x 2 metre quad in the XY plane facing +Z, uv 0..1.
MeshData makeQuad() {
    MeshData quad;
    const float corners[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
    for (int i = 0; i < 4; ++i) {
        MeshVertex v{};
        v.position[0] = corners[i][0];
        v.position[1] = corners[i][1];
        v.normal[2] = 1.0f;
        v.uv[0] = corners[i][0] * 0.5f + 0.5f;
        v.uv[1] = 0.5f - corners[i][1] * 0.5f;
        v.tangent[0] = 1.0f;
        v.tangent[3] = 1.0f;
        quad.vertices.push_back(v);
    }
    quad.indices = {0, 1, 2, 0, 2, 3};
    return quad;
}

// Shades `draws` with and without the pre-pass: the HDR images must be identical, the counted fragments lower with it.
// Returns the counts (with, without) of the lit fragments.
std::pair<int64_t, int64_t> compare(Scene &scene, const Camera &camera, const std::vector<MeshDraw> &draws, const std::vector<RenderLight> &lights) {
    std::pair<int64_t, int64_t> fragments{0, 0};
    std::vector<float> images[2];
    for (int pass = 0; pass < 2; ++pass) {
        RenderView view = viewOf(camera, scene.width, scene.height, draws, lights);
        view.depthPrepass = pass == 0;
        view.countOverdraw = true;
        for (int frame = 0; frame < 3; ++frame) { // the counter is read back when its frame slot is reused
            scene.renderer->renderFrame(view, frame == 2);
        }
        images[pass] = scene.hdr();
        const nlohmann::json counters = scene.stats();
        (pass == 0 ? fragments.first : fragments.second) = counters["render.overdraw.fragments"].get<int64_t>();
        const int64_t expectedPrepass = pass == 0 ? 1 : 0;
        CHECK(counters["render.depth_prepass"].get<int64_t>() == expectedPrepass);
    }
    const bool same = images[0] == images[1];
    CHECK_MESSAGE(same, "the image changed with the pre-pass");
    return fragments;
}

} // namespace

TEST_CASE("Prepass: the spheres and the transparent panes look the same with and without it") {
    CleanRun clean;
    Scene scene(128, 128);
    for (const char *name : {"spheres", "transparent"}) {
        std::string error;
        TestScene test;
        REQUIRE_MESSAGE(buildTestScene(*scene.renderer, name, &test, &error), error);
        const auto [with, without] = compare(scene, test.camera, test.draws, test.lights);
        CHECK_MESSAGE(with > 0, name);
        CHECK_MESSAGE(with <= without, name);
        const int64_t limit = static_cast<int64_t>(scene.width) * scene.height * 2; // blend panes are shaded on top of the opaque wall
        CHECK_MESSAGE(with <= limit, name);
    }
}

TEST_CASE("Prepass: an alpha-masked plane in front of a sphere cuts the same holes with and without it") {
    CleanRun clean;
    Scene scene(128, 128);
    std::string error;
    const MeshHandle sphereMesh = scene.renderer->createMesh(makeUvSphere(0.6f, 64, 32), "sphere", &error);
    const MeshHandle quadMesh = scene.renderer->createMesh(makeQuad(), "quad", &error);
    REQUIRE_MESSAGE(!sphereMesh.isNull(), error);
    REQUIRE_MESSAGE(!quadMesh.isNull(), error);

    // 16 x 16 texels, 2 x 2 checker of opaque and transparent cells (the alpha is what the mask tests); a linear sampler blurs the edges
    TextureData texels;
    texels.width = texels.height = 16;
    texels.format = GpuFormat::Rgba8Srgb;
    texels.pixels.resize(16 * 16 * 4);
    for (uint32_t y = 0; y < 16; ++y) {
        for (uint32_t x = 0; x < 16; ++x) {
            uint8_t *p = &texels.pixels[(y * 16 + x) * 4];
            p[0] = 255;
            p[1] = 200;
            p[2] = 120;
            p[3] = ((x / 4 + y / 4) % 2 == 0) ? 255 : 0;
        }
    }
    const TextureHandle texture = scene.renderer->createTexture(texels, "alpha_checker", &error);
    REQUIRE_MESSAGE(!texture.isNull(), error);

    MaterialDesc maskDesc;
    maskDesc.alphaMode = MaterialAlphaMode::Mask;
    maskDesc.doubleSided = true;
    maskDesc.textures[0] = texture;
    MeshDraw plane;
    plane.mesh = quadMesh;
    plane.material = scene.renderer->createMaterial(maskDesc, "mask", &error);
    REQUIRE_MESSAGE(!plane.material.isNull(), error);
    plane.model[14] = 0.4f; // z: in front of the sphere
    MaterialDesc sphereDesc;
    sphereDesc.baseColor[0] = 0.2f;
    sphereDesc.baseColor[1] = 0.6f;
    sphereDesc.baseColor[2] = 0.9f;
    MeshDraw sphere;
    sphere.mesh = sphereMesh;
    sphere.material = scene.renderer->createMaterial(sphereDesc, "sphere", &error);
    REQUIRE_MESSAGE(!sphere.material.isNull(), error);

    RenderLight sun;
    sun.type = LightType::Directional;
    sun.direction[0] = 0.3f;
    sun.direction[1] = -0.5f;
    sun.direction[2] = -0.8f;
    sun.intensity = 3.0f;
    Camera camera;
    camera.position = {0.0f, 0.0f, 4.0f};
    camera.target = {0.0f, 0.0f, 0.0f};
    // the plane is submitted first and the sphere second, so without the pre-pass the sphere is shaded under the holes of the plane too
    const auto [with, without] = compare(scene, camera, {plane, sphere}, {sun});
    CHECK(with > 0);
    CHECK_MESSAGE(with < without, "with " << with << " without " << without);
}

TEST_CASE("Prepass: draws, pass timing and the switch show up in the stats") {
    CleanRun clean;
    Scene scene(64, 64);
    std::string error;
    TestScene test;
    REQUIRE_MESSAGE(buildTestScene(*scene.renderer, "transparent", &test, &error), error);
    REQUIRE(test.draws.size() == 4); // the wall and three blend panes: only the wall is opaque
    RenderView view = viewOf(test.camera, 64, 64, test.draws, test.lights);
    view.gpuCull = false; // the pre-pass draws counted here are the direct ones
    for (int frame = 0; frame < 3; ++frame) {
        scene.renderer->renderFrame(view, false);
    }
    nlohmann::json counters = scene.stats();
    CHECK(counters["render.depth_prepass"] == 1);
    CHECK(counters["render.depthPrepass.draws"] == 3); // one per frame
    if (scene.device->timestampsSupported()) { // gpu.pass.depth_prepass.us
        const std::vector<GpuPassTime> passes = scene.device->passTimes();
        const bool timed = std::any_of(passes.begin(), passes.end(), [](const GpuPassTime &pass) { return pass.name == "depth_prepass" && pass.samples > 0; });
        CHECK_MESSAGE(timed, "no timing for the depth_prepass pass");
    }
    CHECK(counters["render.overdraw.pixels"].get<int64_t>() == 64 * 64);

    view.depthPrepass = false;
    scene.renderer->renderFrame(view, false);
    counters = scene.stats();
    CHECK(counters["render.depth_prepass"] == 0);
    CHECK(counters["render.depthPrepass.draws"] == 3);

    view.depthPrepass = true;
    view.debugView = DebugView::BaseColor; // the unlit views have no pre-pass
    scene.renderer->renderFrame(view, false);
    counters = scene.stats();
    CHECK(counters["render.depth_prepass"] == 0);
    CHECK(counters["render.depthPrepass.draws"] == 3);
}
