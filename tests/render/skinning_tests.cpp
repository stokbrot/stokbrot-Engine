// GPU skinning (Task 7.8c, decision 055): an identity palette draws exactly the static mesh, a bent palette changes the picture, draws that share
// a palette share one deformation, and bad skin data is refused.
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
        path = fs::temp_directory_path() / ("stok_skinning_test_" + std::to_string(counter++) + "_" +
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
    TestScene scene; // the "skinned" scene: draws[0] straight, draws[1] bent, draws[2] the ground
    Rig() {
        std::string error;
        REQUIRE_MESSAGE(vfs.mountFolder("engine", STOK_TEST_ENGINE_ASSETS, 0, false, &error), error);
        REQUIRE_MESSAGE(vfs.mountFolder("cache", cache.path, 0, true, &error), error);
        device = GpuDevice::create({}, &error);
        REQUIRE_MESSAGE(device != nullptr, error);
        renderer = Renderer::create(*device, {.width = WIDTH, .height = HEIGHT, .vfs = &vfs}, &error);
        REQUIRE_MESSAGE(renderer != nullptr, error);
        REQUIRE_MESSAGE(buildTestScene(*renderer, "skinned", &scene, &error), error);
    }
    std::vector<float> render(const std::vector<MeshDraw> &draws, nlohmann::json *counters) {
        RenderView view{.clearColor = {0.02f, 0.03f, 0.05f, 1.0f}};
        const glm::mat4 viewProjection = cameraViewProjection(scene.camera, static_cast<float>(WIDTH) / static_cast<float>(HEIGHT));
        std::copy(&viewProjection[0][0], &viewProjection[0][0] + 16, view.list.camera.viewProjection);
        std::copy(&scene.camera.position[0], &scene.camera.position[0] + 3, view.list.camera.position);
        view.list.draws = draws;
        view.list.lights = scene.lights;
        std::copy(scene.ambient, scene.ambient + 3, view.list.ambient);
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

TEST_CASE("Skinning: a draw with an identity palette is pixel exact the static mesh") {
    CleanRun clean;
    Rig rig;
    MeshDraw skinned = rig.scene.draws[0];
    MeshDraw plain = skinned;
    plain.skinMatrices = nullptr;
    plain.skinJointCount = 0;
    const MeshDraw ground = rig.scene.draws[2];
    nlohmann::json a, b;
    const std::vector<float> withPalette = rig.render({skinned, ground}, &a);
    const std::vector<float> withoutPalette = rig.render({plain, ground}, &b);
    CHECK(a["render.skin.instances"].get<int64_t>() == 1);
    CHECK(a["render.skin.vertices"].get<int64_t>() == 221);
    CHECK(b["render.skin.instances"].get<int64_t>() == 0);
    CHECK(withPalette == withoutPalette);
}

TEST_CASE("Skinning: a bent palette changes the picture and draws with the same palette share one deformation") {
    CleanRun clean;
    Rig rig;
    const MeshDraw straight = rig.scene.draws[0];
    const MeshDraw bent = rig.scene.draws[1];
    MeshDraw twin = bent; // same mesh, same palette pointer, another place
    twin.model[12] += 2.0f;
    nlohmann::json one, three;
    const std::vector<float> straightImage = rig.render({straight}, &one);
    const std::vector<float> bentImage = rig.render({bent}, &one);
    rig.render({bent, twin, straight}, &three);
    CHECK(straightImage != bentImage);
    CHECK(three["render.skin.instances"].get<int64_t>() == 2); // bent and twin share, straight is its own
    CHECK(three["render.skin.vertices"].get<int64_t>() == 442);
    CHECK(three["render.skin.joints"].get<int64_t>() == 6);
}

TEST_CASE("Skinning: a mesh whose skin stream does not match its vertices is refused") {
    CleanRun clean;
    Rig rig;
    MeshData mesh = makeColorCube();
    mesh.skin.resize(3); // 24 vertices
    std::string error;
    CHECK(rig.renderer->createMesh(mesh, "bad_skin_count", &error).isNull());
    CHECK(error.find("skin entries") != std::string::npos);

    mesh.skin.assign(mesh.vertices.size(), MeshSkinVertex{{0, 0, 0, 0}, {1, 0, 0, 0}});
    mesh.skin[5].joints[1] = MAX_SKIN_JOINTS; // out of range
    error.clear();
    CHECK(rig.renderer->createMesh(mesh, "bad_skin_joint", &error).isNull());
    CHECK(error.find("joint") != std::string::npos);

    mesh.skin[5].joints[1] = 0;
    mesh.skin[5].weights[1] = -0.5f; // negative weight
    CHECK(rig.renderer->createMesh(mesh, "bad_skin_weight", &error).isNull());

    mesh.skin[5].weights[1] = 0.0f;
    const MeshHandle good = rig.renderer->createMesh(mesh, "good_skin", &error);
    CHECK_MESSAGE(!good.isNull(), error);
    CHECK(rig.renderer->destroyMesh(good));
}
