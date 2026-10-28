// The upload path, vertex pulling and indexed drawing (Task 2.7), through the renderer's meshes and the test cube. The shaders
// come from the build folder (STOK_TEST_ENGINE_ASSETS).
#include "stok/core/vfs.hpp"
#include "stok/gpu/gpu_device.hpp"
#include "stok/render/renderer.hpp"
#include "stok/render/test_scene.hpp"

#include <doctest/doctest.h>

#include <atomic>
#include <cmath>
#include <filesystem>
#include <memory>
#include <string>

namespace {

using namespace stok;
// The renderer uploads two 1x1 fallback textures (white, flat normal) when it is created (Task 5.1).
constexpr uint64_t FALLBACK_UPLOADS = 3; // 2 fallback textures + the identity grading LUT (Task 13.2a)
constexpr uint64_t FALLBACK_BYTES = 8 + 1024 * 32 * 8;
constexpr uint64_t FALLBACK_TEXTURES = 2;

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
        path = fs::temp_directory_path() / ("stok_mesh_test_" + std::to_string(counter++) + "_" +
                                            std::to_string(fs::file_time_type::clock::now().time_since_epoch().count()));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

// A device, a renderer with the real shaders and a writable cache:// folder.
struct Scene {
    TempDir cache;
    Vfs vfs;
    std::unique_ptr<GpuDevice> device;
    std::unique_ptr<Renderer> renderer;
    explicit Scene(uint32_t width = 128, uint32_t height = 96) {
        std::string error;
        REQUIRE_MESSAGE(vfs.mountFolder("engine", STOK_TEST_ENGINE_ASSETS, 0, false, &error), error);
        REQUIRE_MESSAGE(vfs.mountFolder("cache", cache.path, 0, true, &error), error);
        device = GpuDevice::create({}, &error);
        REQUIRE_MESSAGE(device != nullptr, error);
        renderer = Renderer::create(*device, {.width = width, .height = height, .vfs = &vfs}, &error);
        REQUIRE_MESSAGE(renderer != nullptr, error);
    }
};

} // namespace

TEST_CASE("Mesh: the test cube has outward counter-clockwise triangles and the colours of its faces") {
    const MeshData cube = makeColorCube(0.5f);
    REQUIRE(cube.vertices.size() == 24);
    REQUIRE(cube.indices.size() == 36);
    for (size_t t = 0; t < cube.indices.size(); t += 3) {
        const MeshVertex &a = cube.vertices[cube.indices[t]];
        const MeshVertex &b = cube.vertices[cube.indices[t + 1]];
        const MeshVertex &c = cube.vertices[cube.indices[t + 2]];
        float e1[3], e2[3], n[3], centre[3];
        for (int i = 0; i < 3; ++i) {
            e1[i] = b.position[i] - a.position[i];
            e2[i] = c.position[i] - a.position[i];
            centre[i] = (a.position[i] + b.position[i] + c.position[i]) / 3.0f;
        }
        n[0] = e1[1] * e2[2] - e1[2] * e2[1];
        n[1] = e1[2] * e2[0] - e1[0] * e2[2];
        n[2] = e1[0] * e2[1] - e1[1] * e2[0];
        // counter-clockwise seen from outside means the normal (right-hand rule) points away from the cube's centre
        CHECK(n[0] * centre[0] + n[1] * centre[1] + n[2] * centre[2] > 0.0f);
    }
    for (const MeshVertex &v : cube.vertices) {
        CHECK(std::fabs(v.position[0]) == doctest::Approx(0.5f));
        CHECK(std::fabs(v.position[1]) <= 0.5f);
    }
}

TEST_CASE("Mesh: the indexed cube is drawn from a buffer address with the right faces towards the camera") {
    CleanRun clean;
    Scene scene;
    std::string error;
    const MeshHandle cube = scene.renderer->createMesh(makeColorCube(), "cube", &error);
    REQUIRE_MESSAGE(!cube.isNull(), error);
    CHECK(scene.renderer->meshCount() == 1);

    const MeshDraw draws[] = {{.mesh = cube, .axisColors = true}};
    RenderView view{.clearColor = {0.0f, 0.0f, 0.0f, 1.0f}, .debugView = DebugView::BaseColor};
    makeTestCubeViewProjection(128.0f / 96.0f, view.list.camera.viewProjection);
    view.list.draws = draws;
    scene.renderer->renderFrame(view, true);
    ImageRgba8 picture;
    REQUIRE_MESSAGE(scene.renderer->readLastCapture(&picture, &error), error);

    auto channel = [&](uint32_t x, uint32_t y, int c) { return int{picture.pixel(x, y)[c]}; };
    auto sum = [&](uint32_t x, uint32_t y) { return channel(x, y, 0) + channel(x, y, 1) + channel(x, y, 2); };
    CHECK(sum(2, 2) == 0); // the clear colour outside the cube
    CHECK(sum(125, 93) == 0);
    // from above, in front and to the right: +Y (green) on top, +Z (blue) on the left, +X (red) on the right
    CHECK(channel(64, 28, 1) == 255);
    CHECK(channel(64, 28, 0) + channel(64, 28, 2) == 0);
    CHECK(channel(45, 62, 2) == 255);
    CHECK(channel(45, 62, 0) + channel(45, 62, 1) == 0);
    CHECK(channel(83, 62, 0) == 255);
    CHECK(channel(83, 62, 1) + channel(83, 62, 2) == 0);
    CHECK(scene.device->uploadStats().uploads == 2 + FALLBACK_UPLOADS); // vertices and indices
    CHECK(scene.device->uploadStats().bytes == 24 * 48 + 36 * 4 + FALLBACK_BYTES);
    CHECK(scene.device->memoryStats().count[static_cast<int>(GpuMemoryTag::Geometry)] == 1); // one arena chunk holds the vertices and the indices
    CHECK(scene.device->memoryStats().count[static_cast<int>(GpuMemoryTag::Staging)] == 0); // staging is gone after the copy
    CHECK(scene.renderer->framesRendered() == 1);
}

TEST_CASE("Mesh: uploadToBuffer checks the handle, the usage and the range before touching Vulkan") {
    CleanRun clean;
    Scene scene(16, 16);
    GpuDevice &device = *scene.device;
    std::string error;
    const uint8_t data[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};

    GpuBufferDesc desc;
    desc.size = 64;
    desc.usage = GpuBufferUsage::Storage | GpuBufferUsage::TransferDst;
    desc.name = "test.target";
    const GpuBufferHandle target = device.createBuffer(desc, &error);
    REQUIRE_MESSAGE(!target.isNull(), error);
    desc.usage = GpuBufferUsage::Storage; // no TransferDst
    desc.name = "test.no_transfer";
    const GpuBufferHandle noTransfer = device.createBuffer(desc, &error);
    REQUIRE_MESSAGE(!noTransfer.isNull(), error);

    CHECK(device.uploadToBuffer(target, 0, data, 16, &error));
    CHECK(device.uploadToBuffer(target, 48, data, 16, &error)); // exactly up to the end
    CHECK(device.uploadStats().uploads == 2 + FALLBACK_UPLOADS);

    CHECK_FALSE(device.uploadToBuffer(target, 49, data, 16, &error)); // one byte too far
    CHECK(error.find("outside buffer 'test.target'") != std::string::npos);
    CHECK_FALSE(device.uploadToBuffer(target, 100, data, 1, &error)); // offset past the end
    CHECK_FALSE(device.uploadToBuffer(target, UINT64_MAX, data, 16, &error)); // offset + size overflows
    CHECK_FALSE(device.uploadToBuffer(noTransfer, 0, data, 16, &error));
    CHECK(error.find("TransferDst") != std::string::npos);
    CHECK_FALSE(device.uploadToBuffer(target, 0, data, 0, &error)); // nothing to upload
    CHECK_FALSE(device.uploadToBuffer(target, 0, nullptr, 16, &error));
    CHECK_FALSE(device.uploadToBuffer(GpuBufferHandle{}, 0, data, 16, &error));
    CHECK(error.find("null or stale") != std::string::npos);
    CHECK(device.uploadStats().uploads == 2 + FALLBACK_UPLOADS); // the refused ones did not count

    GpuBufferHandle stale = target;
    CHECK(device.destroyBuffer(stale));
    CHECK_FALSE(device.uploadToBuffer(stale, 0, data, 16, &error));
    CHECK(device.destroyBuffer(noTransfer));
    CHECK(device.memoryStats().count[static_cast<int>(GpuMemoryTag::Staging)] == 0);
}

TEST_CASE("Mesh: bufferAddress is only given for DeviceAddress buffers") {
    CleanRun clean;
    Scene scene(16, 16);
    GpuDevice &device = *scene.device;
    std::string error;
    GpuBufferDesc desc;
    desc.size = 256;
    desc.usage = GpuBufferUsage::DeviceAddress | GpuBufferUsage::TransferDst;
    desc.name = "test.addressed";
    GpuBufferHandle addressed = device.createBuffer(desc, &error);
    REQUIRE_MESSAGE(!addressed.isNull(), error);
    desc.usage = GpuBufferUsage::Storage;
    desc.name = "test.plain";
    GpuBufferHandle plain = device.createBuffer(desc, &error);
    REQUIRE_MESSAGE(!plain.isNull(), error);

    const uint64_t address = device.bufferAddress(addressed);
    CHECK(address != 0);
    CHECK(address % 4 == 0);
    CHECK(device.bufferAddress(plain) == 0);
    CHECK(device.bufferAddress(GpuBufferHandle{}) == 0);
    device.destroyBuffer(addressed);
    CHECK(device.bufferAddress(addressed) == 0); // stale
    device.destroyBuffer(plain);
}

TEST_CASE("Mesh: broken meshes are refused with a clear message and leak nothing") {
    CleanRun clean;
    Scene scene(16, 16);
    std::string error;
    MeshData mesh = makeColorCube();

    CHECK(scene.renderer->createMesh({}, "empty", &error).isNull());
    CHECK(error.find("mesh 'empty'") != std::string::npos);
    mesh.indices.push_back(0); // 37 indices
    CHECK(scene.renderer->createMesh(mesh, "not_triangles", &error).isNull());
    CHECK(error.find("multiple of 3") != std::string::npos);
    mesh.indices.pop_back();
    mesh.indices[5] = 24; // one past the last vertex
    CHECK(scene.renderer->createMesh(mesh, "bad_index", &error).isNull());
    CHECK(error.find("index 24 is past the last of 24 vertices") != std::string::npos);
    CHECK(scene.renderer->meshCount() == 0);
    CHECK(scene.device->memoryStats().count[static_cast<int>(GpuMemoryTag::Geometry)] == 0);
    CHECK(scene.device->uploadStats().uploads == FALLBACK_UPLOADS); // refused before anything was uploaded

    // a renderer without a vfs has no mesh pipeline
    std::string noVfsError;
    scene.renderer.reset(); // only one device may exist at a time
    scene.device.reset();
    auto device = GpuDevice::create({}, &noVfsError);
    REQUIRE_MESSAGE(device != nullptr, noVfsError);
    auto bare = Renderer::create(*device, {.width = 16, .height = 16}, &noVfsError);
    REQUIRE_MESSAGE(bare != nullptr, noVfsError);
    CHECK(bare->createMesh(makeColorCube(), "cube", &error).isNull());
    CHECK(error.find("no mesh pipeline") != std::string::npos);
}

TEST_CASE("Mesh: destroying a mesh that frames in flight still draw is safe, and live meshes go with the renderer") {
    CleanRun clean;
    Scene scene(32, 24);
    std::string error;
    const MeshHandle first = scene.renderer->createMesh(makeColorCube(), "first", &error);
    const MeshHandle second = scene.renderer->createMesh(makeColorCube(0.25f), "second", &error);
    REQUIRE_MESSAGE(!first.isNull(), error);
    REQUIRE_MESSAGE(!second.isNull(), error);
    CHECK(scene.renderer->meshCount() == 2);

    const MeshDraw draws[] = {{.mesh = first, .axisColors = true}};
    RenderView view{.debugView = DebugView::BaseColor};
    makeTestCubeViewProjection(32.0f / 24.0f, view.list.camera.viewProjection);
    view.list.draws = draws;
    for (int frame = 0; frame < 3; ++frame) {
        scene.renderer->renderFrame(view, false); // the GPU may still be on the last of these when the mesh goes
    }
    CHECK(scene.renderer->destroyMesh(first));
    CHECK_FALSE(scene.renderer->destroyMesh(first)); // already gone: harmless
    CHECK_FALSE(scene.renderer->destroyMesh(MeshHandle{}));
    CHECK(scene.renderer->meshCount() == 1);
    scene.renderer->renderFrame({}, false);
    scene.renderer->renderFrame({}, false);
    // `second` is still alive here: the renderer's destructor frees it (CleanRun checks that nothing leaked)
}

TEST_CASE("RenderList: a shadow-only draw is not drawn in the colour pass, lights are accepted") {
    CleanRun clean;
    Scene scene;
    std::string error;
    const MeshHandle cube = scene.renderer->createMesh(makeColorCube(), "cube", &error);
    REQUIRE_MESSAGE(!cube.isNull(), error);

    const MeshDraw shadowOnly[] = {{.mesh = cube, .axisColors = true, .flags = DRAW_SHADOW_ONLY | DRAW_CASTS_SHADOW}};
    const RenderLight lights[] = {{.type = LightType::Directional}, {.type = LightType::Point}};
    RenderView view{.clearColor = {0.0f, 0.0f, 0.0f, 1.0f}, .debugView = DebugView::BaseColor};
    makeTestCubeViewProjection(128.0f / 96.0f, view.list.camera.viewProjection);
    view.list.draws = shadowOnly;
    view.list.lights = lights;
    scene.renderer->renderFrame(view, true);
    ImageRgba8 picture;
    REQUIRE_MESSAGE(scene.renderer->readLastCapture(&picture, &error), error);
    CHECK(picture.pixel(64, 28)[0] + picture.pixel(64, 28)[1] + picture.pixel(64, 28)[2] == 0); // where the cube's top would be
}
