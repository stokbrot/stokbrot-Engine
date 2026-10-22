// Materials and per-draw data (Task 5.1): the renderer's material buffer, churn without leaks, refused input and the stats.
#include "stok/core/frame_stats.hpp"
#include "stok/core/vfs.hpp"
#include "stok/gpu/gpu_device.hpp"
#include "stok/render/renderer.hpp"
#include "stok/render/test_scene.hpp"

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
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
        path = fs::temp_directory_path() / ("stok_material_test_" + std::to_string(counter++) + "_" +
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
    Scene() {
        std::string error;
        REQUIRE_MESSAGE(vfs.mountFolder("engine", STOK_TEST_ENGINE_ASSETS, 0, false, &error), error);
        REQUIRE_MESSAGE(vfs.mountFolder("cache", cache.path, 0, true, &error), error);
        device = GpuDevice::create({}, &error);
        REQUIRE_MESSAGE(device != nullptr, error);
        renderer = Renderer::create(*device, {.width = 64, .height = 48, .vfs = &vfs}, &error);
        REQUIRE_MESSAGE(renderer != nullptr, error);
    }
};

MaterialDesc flat(float r, float g, float b) {
    MaterialDesc desc;
    desc.baseColor[0] = r;
    desc.baseColor[1] = g;
    desc.baseColor[2] = b;
    return desc;
}

nlohmann::json statsOf(Scene &scene, const fs::path &file) {
    FrameStats stats;
    scene.renderer->reportStats(stats);
    std::string error;
    REQUIRE_MESSAGE(stats.writeJson(file, &error), error);
    std::ifstream in(file);
    return nlohmann::json::parse(in)["counters"];
}

} // namespace

TEST_CASE("Material: a draw shows the base colour of its material and updateMaterial changes it") {
    CleanRun clean;
    Scene scene;
    std::string error;
    const MeshHandle cube = scene.renderer->createMesh(makeColorCube(), "cube", &error);
    REQUIRE_MESSAGE(!cube.isNull(), error);
    const MaterialHandle material = scene.renderer->createMaterial(flat(1.0f, 0.0f, 0.0f), "red", &error);
    REQUIRE_MESSAGE(!material.isNull(), error);

    const MeshDraw draws[] = {{.mesh = cube, .material = material}};
    RenderView view{.clearColor = {0.0f, 0.0f, 0.0f, 1.0f}, .debugView = DebugView::BaseColor};
    makeTestCubeViewProjection(64.0f / 48.0f, view.list.camera.viewProjection);
    view.list.draws = draws;
    ImageRgba8 picture;
    auto centre = [&] {
        scene.renderer->renderFrame(view, true);
        REQUIRE_MESSAGE(scene.renderer->readLastCapture(&picture, &error), error);
        return picture.pixel(32, 24);
    };
    const uint8_t *pixel = centre();
    CHECK(pixel[0] == 255);
    CHECK(pixel[1] + pixel[2] == 0);

    REQUIRE_MESSAGE(scene.renderer->updateMaterial(material, flat(0.0f, 0.0f, 1.0f), &error), error);
    pixel = centre();
    CHECK(pixel[2] == 255);
    CHECK(pixel[0] + pixel[1] == 0);
    CHECK(scene.renderer->materialDesc(material)->baseColor[2] == 1.0f);
    CHECK(scene.renderer->destroyMaterial(material));
}

TEST_CASE("Material: bad input is refused with a message and nothing changes") {
    CleanRun clean;
    Scene scene;
    Renderer &renderer = *scene.renderer;
    std::string error;
    CHECK(renderer.materialCount() == 0);

    MaterialDesc nan = flat(1.0f, 1.0f, 1.0f);
    nan.roughness = std::numeric_limits<float>::quiet_NaN();
    CHECK(renderer.createMaterial(nan, "nan", &error).isNull());
    CHECK(error.find("material 'nan'") != std::string::npos);
    MaterialDesc cutoff;
    cutoff.alphaCutoff = 1.5f;
    CHECK(renderer.createMaterial(cutoff, "cutoff", &error).isNull());
    CHECK(error.find("alpha cutoff") != std::string::npos);

    TextureData data = makeCheckerTexture(4, 4);
    TextureHandle texture = renderer.createTexture(data, "checker", &error);
    REQUIRE_MESSAGE(!texture.isNull(), error);
    MaterialDesc textured;
    textured.textures[static_cast<size_t>(MaterialTextureSlot::BaseColor)] = texture;
    const MaterialHandle material = renderer.createMaterial(textured, "textured", &error);
    REQUIRE_MESSAGE(!material.isNull(), error);
    CHECK(renderer.destroyMaterial(material));
    CHECK(renderer.destroyTexture(texture));
    CHECK(renderer.createMaterial(textured, "stale_texture", &error).isNull()); // the texture is gone
    CHECK(error.find("destroyed texture") != std::string::npos);

    CHECK_FALSE(renderer.destroyMaterial(material)); // stale
    CHECK_FALSE(renderer.updateMaterial(material, MaterialDesc{}, &error));
    CHECK(renderer.materialDesc(material) == nullptr);
    CHECK_FALSE(renderer.destroyMaterial({}));
    CHECK(renderer.materialCount() == 0);
}

TEST_CASE("Material: the stats list the materials and the buffer bytes") {
    CleanRun clean;
    Scene scene;
    TempDir out;
    std::string error;
    const MeshHandle cube = scene.renderer->createMesh(makeColorCube(), "cube", &error);
    REQUIRE_MESSAGE(!cube.isNull(), error);
    std::vector<MaterialHandle> materials;
    for (int i = 0; i < 5; ++i) {
        materials.push_back(scene.renderer->createMaterial(flat(0.1f * float(i), 0.5f, 0.5f), "m", &error));
        REQUIRE_MESSAGE(!materials.back().isNull(), error);
    }
    const MeshDraw draws[] = {{.mesh = cube, .material = materials[0]}, {.mesh = cube, .material = materials[4]}};
    RenderView view{.debugView = DebugView::BaseColor};
    makeTestCubeViewProjection(64.0f / 48.0f, view.list.camera.viewProjection);
    view.list.draws = draws;
    scene.renderer->renderFrame(view, false);
    scene.renderer->renderFrame(view, false);

    const nlohmann::json counters = statsOf(scene, out.path / "stats.json");
    CHECK(counters["render.materials"] == 5);
    CHECK(counters["render.materialBufferBytes"].get<int64_t>() > 0);
    CHECK(counters["render.drawBufferBytes"].get<int64_t>() > 0);
    for (MaterialHandle material : materials) {
        CHECK(scene.renderer->destroyMaterial(material));
    }
    CHECK(statsOf(scene, out.path / "stats2.json")["render.materials"] == 0);
}

TEST_CASE("Material: 10000 create, update and destroy operations leak nothing and the buffers stay small") {
    CleanRun clean;
    Scene scene;
    TempDir out;
    Renderer &renderer = *scene.renderer;
    std::string error;
    const MeshHandle cube = renderer.createMesh(makeColorCube(), "cube", &error);
    REQUIRE_MESSAGE(!cube.isNull(), error);
    TextureHandle textures[2] = {renderer.createTexture(makeCheckerTexture(4, 4), "a", &error),
                                 renderer.createTexture(makeCheckerTexture(8, 8), "b", &error)};
    REQUIRE(!textures[0].isNull());
    REQUIRE(!textures[1].isNull());

    uint32_t state = 12345;
    auto next = [&](uint32_t bound) {
        state = state * 1664525u + 1013904223u;
        return (state >> 8) % bound;
    };
    std::vector<MaterialHandle> live;
    RenderView view{.debugView = DebugView::BaseColor};
    makeTestCubeViewProjection(64.0f / 48.0f, view.list.camera.viewProjection);
    for (int op = 0; op < 10000; ++op) {
        const uint32_t kind = next(3);
        if (live.empty() || (kind == 0 && live.size() < 200)) {
            MaterialDesc desc = flat(float(next(256)) / 255.0f, 0.5f, 0.5f);
            desc.textures[next(5)] = textures[next(2)];
            const MaterialHandle material = renderer.createMaterial(desc, "churn", &error);
            REQUIRE_MESSAGE(!material.isNull(), error);
            live.push_back(material);
        } else if (kind == 1) {
            MaterialDesc desc = flat(float(next(256)) / 255.0f, 0.25f, 0.75f);
            desc.alphaMode = next(2) ? MaterialAlphaMode::Mask : MaterialAlphaMode::Opaque;
            desc.textures[next(5)] = textures[next(2)];
            REQUIRE_MESSAGE(renderer.updateMaterial(live[next(uint32_t(live.size()))], desc, &error), error);
        } else {
            const size_t at = next(uint32_t(live.size()));
            REQUIRE(renderer.destroyMaterial(live[at]));
            live[at] = live.back();
            live.pop_back();
        }
        REQUIRE(renderer.materialCount() == int64_t(live.size()));
        if (op % 250 == 0 && !live.empty()) { // frames in between read the buffers the churn rewrites
            const MeshDraw draws[] = {{.mesh = cube, .material = live[next(uint32_t(live.size()))]}};
            view.list.draws = draws;
            renderer.renderFrame(view, false);
        }
    }
    const nlohmann::json counters = statsOf(scene, out.path / "churn.json");
    CHECK(counters["render.materials"].get<int64_t>() == int64_t(live.size()));
    CHECK(counters["render.materialBufferBytes"].get<int64_t>() <= 2 * 512 * 96); // at most 200 live (+ the default): a few doublings, no growth per op
    for (MaterialHandle material : live) {
        CHECK(renderer.destroyMaterial(material));
    }
    CHECK(renderer.materialCount() == 0);
    for (TextureHandle texture : textures) {
        CHECK(renderer.destroyTexture(texture));
    }
    for (int i = 0; i < 3; ++i) {
        renderer.renderFrame({}, false);
    }
    CHECK(renderer.textureCount() == 0);
}
