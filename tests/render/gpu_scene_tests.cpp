// The GPU scene (Task 10.2): render.gpu_scene changes how the instance table is written, never the image, and a static scene uploads nothing.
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
        path = fs::temp_directory_path() / ("stok_gpu_scene_test_" + std::to_string(counter++) + "_" +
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

} // namespace

TEST_CASE("GpuScene: the lit and the unlit views look the same with the instance table on and off") {
    CleanRun clean;
    Scene scene(128, 128);
    for (const char *name : {"spheres", "transparent"}) {
        std::string error;
        TestScene test;
        REQUIRE_MESSAGE(buildTestScene(*scene.renderer, name, &test, &error), error);
        for (const DebugView debug : {DebugView::None, DebugView::BaseColor}) {
            std::vector<float> images[2];
            for (int mode = 0; mode < 2; ++mode) {
                RenderView view = viewOf(test.camera, scene.width, scene.height, test.draws, test.lights);
                view.gpuScene = mode == 0;
                view.debugView = debug;
                for (int frame = 0; frame < 3; ++frame) {
                    scene.renderer->renderFrame(view, frame == 2);
                }
                images[mode] = scene.hdr();
            }
            const bool same = images[0] == images[1];
            CHECK_MESSAGE(same, name << ": the image changed with render.gpu_scene");
        }
    }
}

TEST_CASE("GpuScene: a static scene uploads nothing and a moved instance uploads one record per frame slot") {
    CleanRun clean;
    Scene scene(64, 64);
    std::string error;
    TestScene test;
    REQUIRE_MESSAGE(buildTestScene(*scene.renderer, "spheres", &test, &error), error);
    const int64_t count = static_cast<int64_t>(test.draws.size());
    REQUIRE(count >= 2);
    std::vector<MeshDraw> draws = test.draws; // the view points at it
    RenderView view = viewOf(test.camera, 64, 64, draws, test.lights);
    const auto render = [&] {
        scene.renderer->renderFrame(view, false);
        return scene.stats();
    };
    for (int frame = 0; frame < GpuDevice::FRAMES_IN_FLIGHT; ++frame) { // every slot sees the table once
        const nlohmann::json counters = render();
        CHECK(counters["render.instances.updated"].get<int64_t>() == count);
    }
    for (int frame = 0; frame < 4; ++frame) {
        const nlohmann::json counters = render();
        CHECK(counters["render.instances.total"].get<int64_t>() == count);
        CHECK(counters["render.instances.updated"].get<int64_t>() == 0);
        CHECK(counters["render.instances.uploadedBytes"].get<int64_t>() == 0);
    }
    draws[1].previousModel[12] = draws[1].model[12];
    draws[1].model[12] += 0.25f;
    for (int frame = 0; frame < GpuDevice::FRAMES_IN_FLIGHT; ++frame) {
        const nlohmann::json counters = render();
        CHECK(counters["render.instances.updated"].get<int64_t>() == 1);
        CHECK(counters["render.instances.uploadedBytes"].get<int64_t>() == 208); // one DrawGpu record (192 bytes before Task 11.9a)
    }
    CHECK(render()["render.instances.updated"].get<int64_t>() == 0);

    view.gpuScene = false; // the old path rebuilds everything every frame
    for (int frame = 0; frame < 2; ++frame) {
        const nlohmann::json counters = render();
        CHECK(counters["render.instances.updated"].get<int64_t>() >= count);
    }
    view.gpuScene = true; // and coming back writes the whole table again
    CHECK(render()["render.instances.updated"].get<int64_t>() == count);
}

TEST_CASE("GpuScene: meshes share the arena, a destroyed mesh is reused and an empty frame loop frees it") {
    CleanRun clean;
    Scene scene(64, 64);
    std::string error;
    const auto counters = [&] { return scene.stats(); };
    CHECK(counters()["render.meshArena.blocks"].get<int64_t>() == 0);

    std::vector<MeshHandle> meshes;
    for (int i = 0; i < 40; ++i) {
        const MeshHandle mesh = scene.renderer->createMesh(i % 2 ? makeColorCube() : makeUvSphere(0.5f, 16, 8), "arena_" + std::to_string(i), &error);
        REQUIRE_MESSAGE(!mesh.isNull(), error);
        meshes.push_back(mesh);
    }
    nlohmann::json now = counters();
    CHECK(now["render.meshArena.blocks"].get<int64_t>() == 40);
    CHECK(now["render.meshArena.chunks"].get<int64_t>() == 1); // forty small meshes: one buffer, not eighty
    const int64_t used = now["render.meshArena.usedBytes"].get<int64_t>();
    CHECK(used > 0);

    for (size_t i = 0; i < meshes.size(); i += 2) {
        CHECK(scene.renderer->destroyMesh(meshes[i]));
    }
    RenderView view{.clearColor = {0, 0, 0, 1}};
    for (int frame = 0; frame < GpuDevice::FRAMES_IN_FLIGHT + 3; ++frame) { // the frames in flight finish, the blocks come back
        scene.renderer->renderFrame(view, false);
    }
    now = counters();
    CHECK(now["render.meshArena.blocks"].get<int64_t>() == 20);
    CHECK(now["render.meshArena.usedBytes"].get<int64_t>() < used);

    const int64_t before = now["render.meshArena.usedBytes"].get<int64_t>();
    for (int i = 0; i < 20; ++i) { // the holes are filled again
        const MeshHandle mesh = scene.renderer->createMesh(makeUvSphere(0.5f, 16, 8), "again_" + std::to_string(i), &error);
        REQUIRE_MESSAGE(!mesh.isNull(), error);
        meshes.push_back(mesh);
    }
    now = counters();
    CHECK(now["render.meshArena.chunks"].get<int64_t>() == 1);
    CHECK(now["render.meshArena.usedBytes"].get<int64_t>() > before);
    for (const MeshHandle mesh : meshes) {
        scene.renderer->destroyMesh(mesh); // (already destroyed ones are harmless)
    }
}

TEST_CASE("GpuScene: frustum culling skips draws outside the view and never changes the image") {
    CleanRun clean;
    Scene scene(128, 128);
    std::string error;
    TestScene test;
    REQUIRE_MESSAGE(buildTestScene(*scene.renderer, "spheres", &test, &error), error);
    std::vector<MeshDraw> draws = test.draws;
    const size_t visibleCount = draws.size();
    const float away[4][3] = {{1000, 0, 0}, {-1000, 0, 0}, {0, 1000, 0}, {0, -1000, 0}};
    for (const auto &offset : away) { // a copy of every draw far to each side of the view: never visible
        for (size_t i = 0; i < visibleCount; ++i) {
            MeshDraw far = test.draws[i];
            for (int axis = 0; axis < 3; ++axis) {
                far.model[12 + axis] += offset[axis];
            }
            draws.push_back(far);
        }
    }
    for (const DebugView debug : {DebugView::None, DebugView::BaseColor}) {
        std::vector<float> images[2];
        int64_t culled[2] = {0, 0};
        int64_t visible[2] = {0, 0};
        for (int mode = 0; mode < 2; ++mode) {
            RenderView view = viewOf(test.camera, scene.width, scene.height, draws, test.lights);
            view.cull = mode == 0;
            view.gpuCull = false; // this case checks the CPU path (the GPU path has its own case below)
            view.debugView = debug;
            for (int frame = 0; frame < 3; ++frame) {
                scene.renderer->renderFrame(view, frame == 2);
            }
            images[mode] = scene.hdr();
            const nlohmann::json counters = scene.stats();
            culled[mode] = counters["render.culled"].get<int64_t>();
            visible[mode] = counters["render.visible"].get<int64_t>();
        }
        CHECK(images[0] == images[1]);
        CHECK(culled[0] >= static_cast<int64_t>(draws.size() - visibleCount));
        CHECK(culled[1] == 0);
        CHECK(visible[0] + culled[0] == static_cast<int64_t>(draws.size()));
        CHECK(visible[1] == static_cast<int64_t>(draws.size()));
    }
}

TEST_CASE("GpuScene: GPU culling draws the same instances and the same image as the CPU path along a camera sweep") {
    CleanRun clean;
    Scene scene(128, 128);
    for (const char *name : {"spheres", "transparent"}) {
        std::string error;
        TestScene test;
        REQUIRE_MESSAGE(buildTestScene(*scene.renderer, name, &test, &error), error);
        std::vector<MeshDraw> draws;
        for (int x = -4; x <= 4; ++x) { // a grid of copies around the scene, so the camera turns across the edge of many boxes
            for (int z = -4; z <= 4; ++z) {
                for (const MeshDraw &source : test.draws) {
                    MeshDraw copy = source;
                    copy.model[12] += static_cast<float>(x) * 7.0f;
                    copy.model[14] += static_cast<float>(z) * 7.0f;
                    draws.push_back(copy);
                }
            }
        }
        int64_t gpuInstances = 0;
        for (int step = 0; step < 8; ++step) {
            Camera camera = test.camera;
            const float angle = static_cast<float>(step) * 0.8f;
            camera.target = camera.position + glm::vec3(std::sin(angle), 0.1f * static_cast<float>(step % 3) - 0.1f, -std::cos(angle));
            std::vector<float> images[2];
            std::vector<uint8_t> visible[2];
            for (int mode = 0; mode < 2; ++mode) {
                RenderView view = viewOf(camera, scene.width, scene.height, draws, test.lights);
                view.gpuCull = mode == 0;
                view.occlusion = false; // the visible sets are compared with the CPU frustum test
                view.captureVisible = true;
                for (int frame = 0; frame < 3; ++frame) {
                    scene.renderer->renderFrame(view, frame == 2);
                }
                images[mode] = scene.hdr();
                REQUIRE_MESSAGE(scene.renderer->readLastVisible(&visible[mode], &error), error);
                if (mode == 0) {
                    gpuInstances += scene.stats()["render.gpuCull.instances"].get<int64_t>();
                }
            }
            CHECK_MESSAGE(visible[0] == visible[1], name << ", step " << step << ": the visible sets differ");
            CHECK_MESSAGE(images[0] == images[1], name << ", step " << step << ": the image changed with render.gpu_cull");
            CHECK(std::count(visible[0].begin(), visible[0].end(), uint8_t{1}) < static_cast<int64_t>(draws.size()));
        }
        CHECK_MESSAGE(gpuInstances > 0, name << ": nothing went through the GPU path");
    }
}

TEST_CASE("GpuScene: occlusion culling hides instances behind walls and never changes the image along a camera sweep") {
    CleanRun clean;
    Scene scene(160, 120);
    std::string error;
    TestScene test;
    REQUIRE_MESSAGE(buildTestScene(*scene.renderer, "occluder_city", &test, &error), error);
    int64_t occluded = 0;
    for (int step = 0; step < 10; ++step) {
        Camera camera = test.camera;
        camera.position = {6.0f * std::sin(static_cast<float>(step)), 4.0f + static_cast<float>(step % 4), 60.0f - 5.0f * static_cast<float>(step)};
        const float angle = 0.15f * static_cast<float>(step % 5) - 0.3f;
        camera.target = camera.position + glm::vec3(std::sin(angle), -0.05f, -std::cos(angle));
        std::vector<float> images[2];
        for (int mode = 0; mode < 2; ++mode) {
            RenderView view = viewOf(camera, scene.width, scene.height, test.draws, test.lights);
            view.occlusion = mode == 0;
            for (int frame = 0; frame < 4; ++frame) { // the history of the first phase needs a frame to settle
                scene.renderer->renderFrame(view, frame == 3);
            }
            images[mode] = scene.hdr();
            if (mode == 0) {
                const nlohmann::json counters = scene.stats();
                CHECK(counters["render.occlusion"].get<int64_t>() == 1);
                occluded += counters["render.occlusion.occluded"].get<int64_t>();
            }
        }
        CHECK_MESSAGE(images[0] == images[1], "step " << step << ": the image changed with render.occlusion");
    }
    CHECK_MESSAGE(occluded > 0, "nothing was occluded");
}

TEST_CASE("GpuScene: meshlets draw the same image as the indexed indirect draws when the device has mesh shaders") {
    CleanRun clean;
    Scene scene(160, 120);
    std::string error;
    TestScene test;
    REQUIRE_MESSAGE(buildTestScene(*scene.renderer, "occluder_city", &test, &error), error);
    int64_t meshletFrames = 0;
    for (int step = 0; step < 6; ++step) {
        Camera camera = test.camera;
        camera.position = {5.0f * std::sin(static_cast<float>(step)), 4.0f + static_cast<float>(step % 3), 60.0f - 7.0f * static_cast<float>(step)};
        camera.target = camera.position + glm::vec3(0.2f * static_cast<float>(step % 3) - 0.2f, -0.05f, -1.0f);
        std::vector<float> images[2];
        for (int mode = 0; mode < 2; ++mode) {
            RenderView view = viewOf(camera, scene.width, scene.height, test.draws, test.lights);
            view.meshlets = mode == 0;
            for (int frame = 0; frame < 4; ++frame) {
                scene.renderer->renderFrame(view, frame == 3);
            }
            images[mode] = scene.hdr();
            if (mode == 0) {
                meshletFrames += scene.stats()["render.meshlets"].get<int64_t>();
            }
        }
        CHECK_MESSAGE(images[0] == images[1], "step " << step << ": the image changed with render.meshlets");
    }
    INFO("without VK_EXT_mesh_shader the test only checks the fallback (render.meshlets stays 0), frames with meshlets: " << meshletFrames);
}

TEST_CASE("GpuScene: no frame creates a pipeline once the renderer exists") {
    CleanRun clean;
    Scene scene(160, 120);
    std::string error;
    TestScene test;
    REQUIRE_MESSAGE(buildTestScene(*scene.renderer, "occluder_city", &test, &error), error);
    for (int frame = 0; frame < 5; ++frame) {
        const RenderView view = viewOf(test.camera, scene.width, scene.height, test.draws, test.lights);
        scene.renderer->renderFrame(view, true);
        CHECK_MESSAGE(scene.stats()["render.pipelines.createdInFrame"].get<int64_t>() == 0, "frame " << frame);
    }
}

TEST_CASE("GpuScene: level of detail drops triangles with distance, force 0 is the old image and the far image stays close") {
    CleanRun clean;
    Scene scene(160, 120);
    std::string error;
    TestScene test;
    REQUIRE_MESSAGE(buildTestScene(*scene.renderer, "lod_field", &test, &error), error);
    struct Result {
        std::vector<float> image;
        int64_t triangles, triangles0, reduced;
    };
    const auto render = [&](const Camera &camera, int force, float bias) {
        RenderView view = viewOf(camera, scene.width, scene.height, test.draws, test.lights);
        view.lodForce = force;
        view.lodBias = bias;
        for (int frame = 0; frame < 3; ++frame) {
            scene.renderer->renderFrame(view, frame == 2);
        }
        const nlohmann::json counters = scene.stats();
        return Result{scene.hdr(), counters["render.lod.triangles"].get<int64_t>(), counters["render.lod.triangles0"].get<int64_t>(),
                      counters["render.lod.reduced"].get<int64_t>()};
    };
    const Result automatic = render(test.camera, -1, 0.0f);
    const Result forced = render(test.camera, 0, 0.0f);
    const Result coarsest = render(test.camera, 2, 0.0f);
    CHECK(forced.triangles == forced.triangles0);
    CHECK(forced.reduced == 0);
    CHECK(automatic.triangles0 == forced.triangles0);
    CHECK_MESSAGE(automatic.triangles < automatic.triangles0 / 2, "the far spheres should use coarser levels: " << automatic.triangles << " of " << automatic.triangles0);
    CHECK(automatic.reduced > 0);
    CHECK(coarsest.triangles <= automatic.triangles);
    // a smaller bias refines: a low budget keeps the near spheres at a finer level than the far ones
    const Result mixed = render(test.camera, -1, -6.0f);
    CHECK(mixed.triangles > automatic.triangles);
    CHECK(mixed.triangles < mixed.triangles0);
    CHECK(render(test.camera, -1, -3.0f).triangles >= automatic.triangles);
    CHECK(render(test.camera, -1, -3.0f).triangles <= mixed.triangles);
    // the automatic image stays close to level 0 (mean absolute difference over the colour channels, 8-bit scale)
    REQUIRE(automatic.image.size() == forced.image.size());
    double sum = 0.0;
    for (size_t i = 0; i < automatic.image.size(); ++i) {
        sum += std::fabs(automatic.image[i] - forced.image[i]);
    }
    const double mean = sum / static_cast<double>(automatic.image.size());
    CHECK_MESSAGE(mean < 0.002, "mean absolute difference " << mean);
}
