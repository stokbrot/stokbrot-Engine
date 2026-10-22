// Cascaded shadow maps on the real GPU (Task 5.5): a caster darkens the ground behind it, a shadow-only draw casts without being seen, the
// shadows are off when asked for, and the shimmer test: moving the camera by a fraction of a shadow texel must not make the shadow edges crawl.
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
        path = fs::temp_directory_path() / ("stok_shadow_test_" + std::to_string(counter++) + "_" +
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
    uint32_t width, height;
    Setup(uint32_t w, uint32_t h, uint32_t shadowSize = 2048) : width(w), height(h) {
        std::string error;
        REQUIRE_MESSAGE(vfs.mountFolder("engine", STOK_TEST_ENGINE_ASSETS, 0, false, &error), error);
        REQUIRE_MESSAGE(vfs.mountFolder("cache", cache.path, 0, true, &error), error);
        device = GpuDevice::create({}, &error);
        REQUIRE_MESSAGE(device != nullptr, error);
        renderer = Renderer::create(*device, {.width = w, .height = h, .vfs = &vfs, .shadowMapSize = shadowSize}, &error);
        REQUIRE_MESSAGE(renderer != nullptr, error);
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
    // one frame of `draws` under `lights` from `camera`, as the linear HDR scene colour
    std::vector<float> render(const Camera &camera, const std::vector<MeshDraw> &draws, const std::vector<RenderLight> &lights, const ShadowSettings &shadow,
                              const float ambient[3]) {
        RenderView view{.clearColor = {0.02f, 0.03f, 0.05f, 1.0f}};
        const glm::mat4 viewProjection = cameraViewProjection(camera, static_cast<float>(width) / static_cast<float>(height));
        std::copy(&viewProjection[0][0], &viewProjection[0][0] + 16, view.list.camera.viewProjection);
        std::copy(&camera.position[0], &camera.position[0] + 3, view.list.camera.position);
        std::copy(ambient, ambient + 3, view.list.ambient);
        view.list.draws = draws;
        view.list.lights = lights;
        view.shadow = shadow;
        renderer->renderFrame(view, true);
        std::vector<float> rgba;
        std::string error;
        REQUIRE_MESSAGE(renderer->readLastHdrCapture(&rgba, &error), error);
        return rgba;
    }
};

float luminance(const std::vector<float> &rgba, size_t pixel) {
    return 0.2126f * rgba[pixel * 4] + 0.7152f * rgba[pixel * 4 + 1] + 0.0722f * rgba[pixel * 4 + 2];
}

// pixels whose luminance differs by more than `threshold`
size_t countDifferent(const std::vector<float> &a, const std::vector<float> &b, float threshold) {
    size_t count = 0;
    for (size_t i = 0; i < a.size() / 4; ++i) {
        if (std::abs(luminance(a, i) - luminance(b, i)) > threshold) {
            ++count;
        }
    }
    return count;
}

// a 1 m cube centred at (x, y, z) scaled by `size`
MeshDraw boxAt(MeshHandle mesh, MaterialHandle material, const glm::vec3 &position, const glm::vec3 &size, uint32_t flags = DRAW_CASTS_SHADOW) {
    MeshDraw draw;
    draw.mesh = mesh;
    draw.material = material;
    draw.flags = flags;
    glm::mat4 model(1.0f);
    model[0][0] = size.x;
    model[1][1] = size.y;
    model[2][2] = size.z;
    model[3] = glm::vec4(position, 1.0f);
    std::copy(&model[0][0], &model[0][0] + 16, draw.model);
    return draw;
}

RenderLight sun(bool casts) {
    RenderLight light;
    light.type = LightType::Directional;
    light.direction[0] = 0.3f;
    light.direction[1] = -1.0f;
    light.direction[2] = -0.2f;
    light.intensity = 3.0f;
    light.castsShadows = casts;
    return light;
}

const float AMBIENT[3] = {0.05f, 0.05f, 0.06f};

Camera topCamera() {
    Camera camera;
    camera.position = {0.0f, 6.0f, 7.0f};
    camera.target = {0.0f, 0.0f, 0.0f};
    camera.fovY = glm::radians(50.0f);
    camera.farPlane = 100.0f;
    return camera;
}

} // namespace

TEST_CASE("Shadow: a box darkens the ground behind it and the stats count the pass") {
    CleanRun clean;
    Setup setup(160, 120);
    std::string error;
    const MeshHandle cube = setup.renderer->createMesh(makeColorCube(), "cube", &error);
    REQUIRE_MESSAGE(!cube.isNull(), error);
    const std::vector<MeshDraw> draws = {boxAt(cube, {}, {0.0f, -0.5f, 0.0f}, {30.0f, 1.0f, 30.0f}), boxAt(cube, {}, {0.0f, 0.5f, 0.0f}, {1.0f, 1.0f, 1.0f})};
    ShadowSettings shadows;
    const std::vector<float> lit = setup.render(topCamera(), draws, {sun(true)}, shadows, AMBIENT);
    const nlohmann::json counters = setup.stats();
    CHECK(counters["render.shadow.cascades"].get<int64_t>() == 4);
    CHECK(counters["render.shadow.casters"].get<int64_t>() == 2);
    CHECK(counters["render.shadow.draws"].get<int64_t>() == 8);
    CHECK(counters["render.shadow.size"].get<int64_t>() == 2048);

    shadows.enabled = false;
    const std::vector<float> flat = setup.render(topCamera(), draws, {sun(true)}, shadows, AMBIENT);
    CHECK(setup.stats()["render.shadow.cascades"].get<int64_t>() == 0);
    // the shadow only ever removes light, and it removes a lot of it somewhere
    size_t darker = 0;
    size_t brighter = 0;
    for (size_t i = 0; i < lit.size() / 4; ++i) {
        const float a = luminance(lit, i);
        const float b = luminance(flat, i);
        darker += (a < b * 0.6f) ? 1 : 0;
        brighter += (a > b + 1e-3f) ? 1 : 0;
    }
    CHECK(darker > 15);
    CHECK(brighter == 0);
}

TEST_CASE("Shadow: a light that does not ask for shadows renders exactly as without them") {
    CleanRun clean;
    Setup setup(96, 72);
    std::string error;
    const MeshHandle cube = setup.renderer->createMesh(makeColorCube(), "cube", &error);
    REQUIRE_MESSAGE(!cube.isNull(), error);
    const std::vector<MeshDraw> draws = {boxAt(cube, {}, {0.0f, -0.5f, 0.0f}, {30.0f, 1.0f, 30.0f}), boxAt(cube, {}, {0.0f, 0.5f, 0.0f}, {1.0f, 1.0f, 1.0f})};
    ShadowSettings on;
    ShadowSettings off;
    off.enabled = false;
    const std::vector<float> a = setup.render(topCamera(), draws, {sun(false)}, on, AMBIENT);
    CHECK(setup.stats()["render.shadow.cascades"].get<int64_t>() == 0);
    const std::vector<float> b = setup.render(topCamera(), draws, {sun(false)}, off, AMBIENT);
    CHECK(a == b);
}

TEST_CASE("Shadow: a shadow-only draw casts a shadow and is not drawn") {
    CleanRun clean;
    Setup setup(160, 120);
    std::string error;
    const MeshHandle cube = setup.renderer->createMesh(makeColorCube(), "cube", &error);
    REQUIRE_MESSAGE(!cube.isNull(), error);
    const MeshDraw ground = boxAt(cube, {}, {0.0f, -0.5f, 0.0f}, {30.0f, 1.0f, 30.0f});
    const ShadowSettings shadows;
    const std::vector<float> empty = setup.render(topCamera(), {ground}, {sun(true)}, shadows, AMBIENT);
    const std::vector<float> hidden =
        setup.render(topCamera(), {ground, boxAt(cube, {}, {0.0f, 0.5f, 0.0f}, {1.0f, 1.0f, 1.0f}, DRAW_SHADOW_ONLY)}, {sun(true)}, shadows, AMBIENT);
    const nlohmann::json counters = setup.stats();
    CHECK(counters["render.shadow.casters"].get<int64_t>() == 2); // the ground and the hidden box
    CHECK(counters["render.draws.opaque"].get<int64_t>() == 1);   // only the ground is drawn
    const std::vector<float> shown = setup.render(topCamera(), {ground, boxAt(cube, {}, {0.0f, 0.5f, 0.0f}, {1.0f, 1.0f, 1.0f})}, {sun(true)}, shadows, AMBIENT);
    CHECK(countDifferent(empty, hidden, 0.02f) > 15); // the shadow is there ...
    CHECK(countDifferent(shown, hidden, 0.02f) > 15); // ... the box itself is not
}

TEST_CASE("Shadow: a draw that does not cast leaves no shadow") {
    CleanRun clean;
    Setup setup(160, 120);
    std::string error;
    const MeshHandle cube = setup.renderer->createMesh(makeColorCube(), "cube", &error);
    REQUIRE_MESSAGE(!cube.isNull(), error);
    const MeshDraw ground = boxAt(cube, {}, {0.0f, -0.5f, 0.0f}, {30.0f, 1.0f, 30.0f});
    const ShadowSettings shadows;
    const std::vector<float> without = setup.render(topCamera(), {ground, boxAt(cube, {}, {0.0f, 0.5f, 0.0f}, {1.0f, 1.0f, 1.0f}, 0u)}, {sun(true)}, shadows, AMBIENT);
    CHECK(setup.stats()["render.shadow.casters"].get<int64_t>() == 1);
    const std::vector<float> with = setup.render(topCamera(), {ground, boxAt(cube, {}, {0.0f, 0.5f, 0.0f}, {1.0f, 1.0f, 1.0f})}, {sun(true)}, shadows, AMBIENT);
    CHECK(countDifferent(without, with, 0.02f) > 15);
}

TEST_CASE("Shadow: a map size outside 256..8192 is refused") {
    CleanRun clean;
    TempDir cache;
    Vfs vfs;
    std::string error;
    REQUIRE_MESSAGE(vfs.mountFolder("engine", STOK_TEST_ENGINE_ASSETS, 0, false, &error), error);
    REQUIRE_MESSAGE(vfs.mountFolder("cache", cache.path, 0, true, &error), error);
    std::unique_ptr<GpuDevice> device = GpuDevice::create({}, &error);
    REQUIRE_MESSAGE(device != nullptr, error);
    CHECK(Renderer::create(*device, {.width = 32, .height = 32, .vfs = &vfs, .shadowMapSize = 100}, &error) == nullptr);
    CHECK(error.find("shadow") != std::string::npos);
    CHECK(Renderer::create(*device, {.width = 32, .height = 32, .vfs = &vfs, .shadowMapSize = 16384}, &error) == nullptr);
}

TEST_CASE("Shadow: the shimmer test, sub-texel camera moves do not make the shadow edges crawl") {
    CleanRun clean;
    // a small map makes the texels big (centimetres), so an unsnapped shadow edge visibly jumps while the camera creeps
    Setup setup(640, 360, 256);
    std::string error;
    TestScene scene;
    REQUIRE_MESSAGE(buildTestScene(*setup.renderer, "shadows", &scene, &error), error);
    // the shadow mask: which pixels are darker than the same frame without shadows. Comparing masks removes the real motion of the geometry.
    auto mask = [&](float shift, bool stabilize) {
        Camera camera = scene.camera;
        camera.position.x += shift;
        camera.target.x += shift;
        ShadowSettings shadows;
        shadows.stabilize = stabilize;
        const std::vector<float> lit = setup.render(camera, scene.draws, scene.lights, shadows, scene.ambient);
        shadows.enabled = false;
        const std::vector<float> flat = setup.render(camera, scene.draws, scene.lights, shadows, scene.ambient);
        std::vector<bool> result(lit.size() / 4);
        for (size_t i = 0; i < result.size(); ++i) {
            result[i] = luminance(lit, i) < luminance(flat, i) * 0.7f;
        }
        return result;
    };
    auto flips = [](const std::vector<bool> &a, const std::vector<bool> &b) {
        size_t count = 0;
        for (size_t i = 0; i < a.size(); ++i) {
            count += (a[i] != b[i]) ? 1 : 0;
        }
        return count;
    };
    constexpr int STEPS = 24;
    constexpr float STEP = 0.0004f;
    size_t flipsStable = 0;
    size_t flipsUnstable = 0;
    std::vector<bool> previousStable = mask(0.0f, true);
    std::vector<bool> previousUnstable = mask(0.0f, false);
    for (int i = 1; i <= STEPS; ++i) {
        std::vector<bool> stable = mask(STEP * static_cast<float>(i), true);
        std::vector<bool> unstable = mask(STEP * static_cast<float>(i), false);
        flipsStable += flips(previousStable, stable);
        flipsUnstable += flips(previousUnstable, unstable);
        previousStable = std::move(stable);
        previousUnstable = std::move(unstable);
    }
    MESSAGE("shadow pixels that flipped over ", STEPS, " steps: stable ", flipsStable, ", unstable ", flipsUnstable);
    CHECK(flipsStable < flipsUnstable);
}

// ---- Task 5.6: spot and point light shadows in the atlas ----

namespace {

RenderLight pointLight(float x, float y, float z, bool casts, float intensity = 80.0f) {
    RenderLight light;
    light.type = LightType::Point;
    light.position[0] = x;
    light.position[1] = y;
    light.position[2] = z;
    light.intensity = intensity;
    light.range = 20.0f;
    light.castsShadows = casts;
    return light;
}

RenderLight spotLight(float x, float y, float z, bool casts) {
    RenderLight light;
    light.type = LightType::Spot;
    light.position[0] = x;
    light.position[1] = y;
    light.position[2] = z;
    light.direction[0] = 0.0f;
    light.direction[1] = -1.0f;
    light.direction[2] = 0.0f;
    light.intensity = 150.0f;
    light.range = 20.0f;
    light.innerConeDegrees = 30.0f;
    light.outerConeDegrees = 50.0f;
    light.castsShadows = casts;
    return light;
}

Camera overheadCamera() {
    Camera camera;
    camera.position = {0.0f, 14.0f, 3.0f};
    camera.target = {0.0f, 0.0f, 0.0f};
    camera.fovY = glm::radians(50.0f);
    camera.farPlane = 100.0f;
    return camera;
}

} // namespace

TEST_CASE("Shadow atlas: a spot light and a box leave a shadow on the ground") {
    CleanRun clean;
    Setup setup(160, 120);
    std::string error;
    const MeshHandle cube = setup.renderer->createMesh(makeColorCube(), "cube", &error);
    REQUIRE_MESSAGE(!cube.isNull(), error);
    const std::vector<MeshDraw> draws = {boxAt(cube, {}, {0.0f, -0.5f, 0.0f}, {30.0f, 1.0f, 30.0f}), boxAt(cube, {}, {0.0f, 1.0f, 0.0f}, {1.5f, 2.0f, 1.5f})};
    const std::vector<RenderLight> lights = {spotLight(-1.5f, 6.0f, 0.0f, true)};
    ShadowSettings shadows;
    const std::vector<float> lit = setup.render(overheadCamera(), draws, lights, shadows, AMBIENT);
    const nlohmann::json counters = setup.stats();
    CHECK(counters["render.shadow.atlas_lights"].get<int64_t>() == 1);
    CHECK(counters["render.shadow.atlas_tiles"].get<int64_t>() == 1);
    CHECK(counters["render.shadow.atlas_dropped"].get<int64_t>() == 0);
    CHECK(counters["render.shadow.atlas_draws"].get<int64_t>() == 2);
    CHECK(counters["render.shadow.cascades"].get<int64_t>() == 0); // no sun
    shadows.atlasBudget = 0;
    const std::vector<float> flat = setup.render(overheadCamera(), draws, lights, shadows, AMBIENT);
    CHECK(setup.stats()["render.shadow.atlas_tiles"].get<int64_t>() == 0);
    size_t darker = 0;
    size_t brighter = 0;
    for (size_t i = 0; i < lit.size() / 4; ++i) {
        darker += luminance(lit, i) < luminance(flat, i) * 0.6f ? 1 : 0;
        brighter += luminance(lit, i) > luminance(flat, i) + 1e-3f ? 1 : 0;
    }
    CHECK(darker > 30);
    CHECK(brighter == 0);
}

TEST_CASE("Shadow atlas: a point light shadows all four sides, one cube face each") {
    CleanRun clean;
    Setup setup(240, 180);
    std::string error;
    const MeshHandle cube = setup.renderer->createMesh(makeColorCube(), "cube", &error);
    REQUIRE_MESSAGE(!cube.isNull(), error);
    std::vector<MeshDraw> draws = {boxAt(cube, {}, {0.0f, -0.5f, 0.0f}, {30.0f, 1.0f, 30.0f})};
    for (const glm::vec2 &offset : {glm::vec2(2.5f, 0.0f), glm::vec2(-2.5f, 0.0f), glm::vec2(0.0f, 2.5f), glm::vec2(0.0f, -2.5f)}) {
        draws.push_back(boxAt(cube, {}, {offset.x, 0.5f, offset.y}, {1.0f, 1.0f, 1.0f}));
    }
    const std::vector<RenderLight> lights = {pointLight(0.0f, 3.0f, 0.0f, true)};
    ShadowSettings shadows;
    const std::vector<float> lit = setup.render(overheadCamera(), draws, lights, shadows, AMBIENT);
    const nlohmann::json counters = setup.stats();
    CHECK(counters["render.shadow.atlas_tiles"].get<int64_t>() == 6);
    CHECK(counters["render.shadow.atlas_draws"].get<int64_t>() == 30); // 5 casters x 6 faces
    shadows.atlasBudget = 0;
    const std::vector<float> flat = setup.render(overheadCamera(), draws, lights, shadows, AMBIENT);
    // which side of the centre each darkened pixel lies on
    size_t sides[4] = {};
    for (uint32_t y = 0; y < setup.height; ++y) {
        for (uint32_t x = 0; x < setup.width; ++x) {
            const size_t i = static_cast<size_t>(y) * setup.width + x;
            if (luminance(lit, i) < luminance(flat, i) * 0.6f) {
                const float dx = static_cast<float>(x) - static_cast<float>(setup.width) * 0.5f;
                const float dy = static_cast<float>(y) - static_cast<float>(setup.height) * 0.5f;
                ++sides[std::abs(dx) > std::abs(dy) ? (dx < 0 ? 0 : 1) : (dy < 0 ? 2 : 3)];
            }
        }
    }
    for (const size_t count : sides) {
        CHECK(count > 25);
    }
    size_t darkened = sides[0] + sides[1] + sides[2] + sides[3];
    CHECK(darkened < static_cast<size_t>(setup.width) * setup.height / 10); // the shadows are localised behind the boxes, not the ground
    // a lone ground has nothing to shade it: no self-shadowing on any cube face
    shadows.atlasBudget = 16;
    const std::vector<MeshDraw> groundOnly = {draws[0]};
    const std::vector<float> groundLit = setup.render(overheadCamera(), groundOnly, lights, shadows, AMBIENT);
    shadows.atlasBudget = 0;
    const std::vector<float> groundFlat = setup.render(overheadCamera(), groundOnly, lights, shadows, AMBIENT);
    CHECK(groundLit == groundFlat);
}

TEST_CASE("Shadow atlas: the budget keeps the lights that are biggest on screen and counts the rest as dropped") {
    CleanRun clean;
    Setup setup(96, 72);
    std::string error;
    const MeshHandle cube = setup.renderer->createMesh(makeColorCube(), "cube", &error);
    REQUIRE_MESSAGE(!cube.isNull(), error);
    const std::vector<MeshDraw> draws = {boxAt(cube, {}, {0.0f, -0.5f, 0.0f}, {30.0f, 1.0f, 30.0f})};
    const std::vector<RenderLight> lights = {pointLight(0, 3, 0, true), pointLight(4, 3, 0, true), pointLight(-4, 3, 0, true), pointLight(0, 3, 4, false)};
    ShadowSettings shadows;
    shadows.atlasBudget = 6;
    setup.render(overheadCamera(), draws, lights, shadows, AMBIENT);
    nlohmann::json counters = setup.stats();
    CHECK(counters["render.shadow.atlas_lights"].get<int64_t>() == 1);
    CHECK(counters["render.shadow.atlas_tiles"].get<int64_t>() == 6);
    CHECK(counters["render.shadow.atlas_dropped"].get<int64_t>() == 2); // the light that does not ask for shadows is not counted
    shadows.atlasBudget = 12;
    setup.render(overheadCamera(), draws, lights, shadows, AMBIENT);
    counters = setup.stats();
    CHECK(counters["render.shadow.atlas_lights"].get<int64_t>() == 2);
    CHECK(counters["render.shadow.atlas_dropped"].get<int64_t>() == 1);
}

TEST_CASE("Shadow atlas: quiet lights render exactly as without the atlas, and the inset only changes its corner") {
    CleanRun clean;
    Setup setup(160, 120);
    std::string error;
    const MeshHandle cube = setup.renderer->createMesh(makeColorCube(), "cube", &error);
    REQUIRE_MESSAGE(!cube.isNull(), error);
    const std::vector<MeshDraw> draws = {boxAt(cube, {}, {0.0f, -0.5f, 0.0f}, {30.0f, 1.0f, 30.0f}), boxAt(cube, {}, {0.0f, 1.0f, 0.0f}, {1.5f, 2.0f, 1.5f})};
    const std::vector<RenderLight> quiet = {spotLight(-1.5f, 6.0f, 0.0f, false), pointLight(2.0f, 3.0f, 1.0f, false)};
    ShadowSettings on;
    ShadowSettings off;
    off.atlasBudget = 0;
    CHECK(setup.render(overheadCamera(), draws, quiet, on, AMBIENT) == setup.render(overheadCamera(), draws, quiet, off, AMBIENT));
    CHECK(setup.stats()["render.shadow.atlas_tiles"].get<int64_t>() == 0);

    const std::vector<RenderLight> asking = {spotLight(-1.5f, 6.0f, 0.0f, true)};
    const std::vector<float> plain = setup.render(overheadCamera(), draws, asking, on, AMBIENT);
    on.showAtlas = true;
    const std::vector<float> inset = setup.render(overheadCamera(), draws, asking, on, AMBIENT);
    const uint32_t side = std::min(setup.width, setup.height) / 2;
    size_t outside = 0;
    size_t inside = 0;
    for (uint32_t y = 0; y < setup.height; ++y) {
        for (uint32_t x = 0; x < setup.width; ++x) {
            const size_t i = static_cast<size_t>(y) * setup.width + x;
            const bool inCorner = x < side && y >= setup.height - side;
            const bool different = std::abs(luminance(plain, i) - luminance(inset, i)) > 1e-4f;
            (inCorner ? inside : outside) += different ? 1 : 0;
        }
    }
    CHECK(outside == 0);
    CHECK(inside > 500);
}

TEST_CASE("Shadow atlas: an atlas size or tile that does not fit is refused") {
    CleanRun clean;
    TempDir cache;
    Vfs vfs;
    std::string error;
    REQUIRE_MESSAGE(vfs.mountFolder("engine", STOK_TEST_ENGINE_ASSETS, 0, false, &error), error);
    REQUIRE_MESSAGE(vfs.mountFolder("cache", cache.path, 0, true, &error), error);
    std::unique_ptr<GpuDevice> device = GpuDevice::create({}, &error);
    REQUIRE_MESSAGE(device != nullptr, error);
    CHECK(Renderer::create(*device, {.width = 32, .height = 32, .vfs = &vfs, .shadowAtlasSize = 100}, &error) == nullptr);
    CHECK(error.find("atlas") != std::string::npos);
    CHECK(Renderer::create(*device, {.width = 32, .height = 32, .vfs = &vfs, .shadowAtlasSize = 2048, .shadowAtlasTile = 600}, &error) == nullptr);
    CHECK(Renderer::create(*device, {.width = 32, .height = 32, .vfs = &vfs, .shadowAtlasSize = 2048, .shadowAtlasTile = 32}, &error) == nullptr);
}
