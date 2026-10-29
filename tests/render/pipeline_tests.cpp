// Shader loading, the graphics pipeline builder and the pipeline cache (Task 2.6), through the renderer's triangle. The real
// shaders come from the build folder (STOK_TEST_ENGINE_ASSETS); broken or missing ones are made in a temporary folder.
#include "stok/core/vfs.hpp"
#include "stok/gpu/gpu_device.hpp"
#include "stok/render/renderer.hpp"

#include <doctest/doctest.h>

#include <atomic>
#include <filesystem>
#include <fstream>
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

// A temporary folder that disappears with the test.
struct TempDir {
    fs::path path;
    TempDir() {
        static std::atomic<int> counter{0};
        path = fs::temp_directory_path() / ("stok_pipeline_test_" + std::to_string(counter++) + "_" +
                                            std::to_string(fs::file_time_type::clock::now().time_since_epoch().count()));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

// engine:// is the build's engine_assets folder (or `engineFolder`), cache:// a writable temporary folder.
struct Mounts {
    Vfs vfs;
    Mounts(const fs::path &engineFolder, const fs::path &cacheFolder) {
        std::string error;
        REQUIRE_MESSAGE(vfs.mountFolder("engine", engineFolder, 0, false, &error), error);
        REQUIRE_MESSAGE(vfs.mountFolder("cache", cacheFolder, 0, true, &error), error);
    }
};

void writeBytes(const fs::path &file, const std::string &bytes) {
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << bytes;
}

std::unique_ptr<GpuDevice> makeDevice() {
    std::string error;
    auto device = GpuDevice::create({}, &error);
    REQUIRE_MESSAGE(device != nullptr, error);
    return device;
}

} // namespace

TEST_CASE("Pipeline: the triangle is drawn with its vertex colours and the clear colour around it") {
    CleanRun clean;
    TempDir cache;
    Mounts mounts(STOK_TEST_ENGINE_ASSETS, cache.path);
    auto device = makeDevice();
    std::string error;
    auto renderer = Renderer::create(*device, {.width = 128, .height = 96, .vfs = &mounts.vfs}, &error);
    REQUIRE_MESSAGE(renderer != nullptr, error);
    renderer->renderFrame({.clearColor = {0.0f, 0.0f, 0.0f, 1.0f}, .drawTestTriangle = true}, true);
    ImageRgba8 picture;
    REQUIRE_MESSAGE(renderer->readLastCapture(&picture, &error), error);
    REQUIRE(picture.width == 128);

    auto channel = [&](uint32_t x, uint32_t y, int c) { return int{picture.pixel(x, y)[c]}; };
    CHECK(channel(2, 2, 0) + channel(2, 2, 1) + channel(2, 2, 2) == 0); // outside the triangle: the clear colour
    CHECK(channel(125, 93, 0) + channel(125, 93, 1) + channel(125, 93, 2) == 0);
    // vertices: top (64, 38) red, bottom right (102, 76) green, bottom left (26, 76) blue; just inside each one that colour
    // dominates (the target is sRGB, so the weaker channels are brighter than their linear share)
    CHECK(channel(64, 42, 0) > 200);
    CHECK(channel(64, 42, 0) > channel(64, 42, 1) + 60);
    CHECK(channel(98, 74, 1) > 200);
    CHECK(channel(98, 74, 1) > channel(98, 74, 0) + 60);
    CHECK(channel(30, 74, 2) > 200);
    CHECK(channel(30, 74, 2) > channel(30, 74, 0) + 60);
    CHECK(channel(64, 60, 3) == 255);
    CHECK(renderer->capturesTaken() == 1);
    CHECK(device->pipelineStats().created == 52); // the 6 camera effect compute pipelines (Task 13.2b), the 3 GTAO compute pipelines (Task 11.7), the light cluster compute pipeline (Task 11.4), the EASU, checker and RCAS pipelines (Task 11.3), the TAA resolve and view (Task 11.2), the 2 velocity compute pipelines and the 2 velocity draws (Task 11.1), the 2 depth pyramid compute pipelines and the occlusion culling pipeline (Task 10.4), the skinning compute pipeline (Task 7.8c), the GPU culling compute pipeline (Task 10.3b), the 2 debug line pipelines (Task 7.2), the wireframe view (Task 5.10), the post chain (4 compute pipelines and the tonemap draw, Task 5.8), the sky and the 5 image-based-lighting compute pipelines (Task 5.7), the atlas inset (Task 5.6), the shadow pipeline (Task 5.5), the triangle, the mesh (single and double sided), the 4 lit variants (opaque or blend, single or double sided), the 2 lit EQUAL variants and 2 depth pre-pass variants (Task 5.3) and the textured quad pipeline
    CHECK(device->pipelineStats().shaderModules == 21);
}

TEST_CASE("Pipeline: a missing shader file is a clear error and leaks nothing") {
    CleanRun clean;
    TempDir engine;
    TempDir cache;
    Mounts mounts(engine.path, cache.path); // no shaders in it
    auto device = makeDevice();
    std::string error;
    CHECK(Renderer::create(*device, {.width = 32, .height = 32, .vfs = &mounts.vfs}, &error) == nullptr);
    CHECK(error.find("engine://shaders/triangle.spv") != std::string::npos);
}

TEST_CASE("Pipeline: a file that is not SPIR-V is refused before Vulkan sees it") {
    CleanRun clean;
    TempDir engine;
    TempDir cache;
    writeBytes(engine.path / "shaders" / "triangle.spv", "this is not a shader, but it is a multiple of four!!");
    Mounts mounts(engine.path, cache.path);
    auto device = makeDevice();
    std::string error;
    CHECK(Renderer::create(*device, {.width = 32, .height = 32, .vfs = &mounts.vfs}, &error) == nullptr);
    CHECK(error.find("not a SPIR-V binary") != std::string::npos);
    CHECK(device->pipelineStats().shaderModules == 0);

    writeBytes(engine.path / "shaders" / "triangle.spv", std::string("\x03\x02\x23\x07\x01\x02\x03", 7)); // right magic, size 7
    CHECK(Renderer::create(*device, {.width = 32, .height = 32, .vfs = &mounts.vfs}, &error) == nullptr);
    CHECK(error.find("not a SPIR-V binary") != std::string::npos);
}

TEST_CASE("Pipeline: the cache is saved at shutdown and the next run gets a cache hit") {
    CleanRun clean;
    TempDir cache;
    Mounts mounts(STOK_TEST_ENGINE_ASSETS, cache.path);
    std::string error;
    {
        auto device = makeDevice();
        auto renderer = Renderer::create(*device, {.width = 32, .height = 32, .vfs = &mounts.vfs}, &error);
        REQUIRE_MESSAGE(renderer != nullptr, error);
        CHECK(device->pipelineStats().cacheHits == 8); // the overlay debug line pipeline, the double-sided mesh and velocity variants, two lit variants, one lit EQUAL and one depth pre-pass variant that share their shaders with one built just before
        CHECK(device->pipelineStats().cacheBytes > 0);
    } // the renderer writes cache://pipeline_cache.bin
    REQUIRE(fs::exists(cache.path / "pipeline_cache.bin"));
    CHECK(fs::file_size(cache.path / "pipeline_cache.bin") > 0);
    {
        auto device = makeDevice();
        auto renderer = Renderer::create(*device, {.width = 32, .height = 32, .vfs = &mounts.vfs}, &error);
        REQUIRE_MESSAGE(renderer != nullptr, error);
        CHECK(device->pipelineStats().created == 52);
        CHECK(device->pipelineStats().cacheHits == 22);
    }
}

TEST_CASE("Pipeline: a corrupt cache file is ignored by the driver and the pipeline is built from scratch") {
    CleanRun clean;
    TempDir cache;
    writeBytes(cache.path / "pipeline_cache.bin", std::string(4096, 'x'));
    Mounts mounts(STOK_TEST_ENGINE_ASSETS, cache.path);
    auto device = makeDevice();
    std::string error;
    auto renderer = Renderer::create(*device, {.width = 32, .height = 32, .vfs = &mounts.vfs}, &error);
    REQUIRE_MESSAGE(renderer != nullptr, error);
    CHECK(device->pipelineStats().created == 52);
    CHECK(device->pipelineStats().cacheHits == 8); // the variants that differ from an earlier one only in the cull mode or blend state still hit what this run cached
    renderer->renderFrame({.drawTestTriangle = true}, false);
}

TEST_CASE("Pipeline: the cache API round trips and a renderer without a vfs only clears") {
    CleanRun clean;
    auto device = makeDevice();
    std::string error;
    CHECK(device->loadPipelineCache(nullptr, 0, &error)); // an empty cache is fine
    const std::vector<uint8_t> data = device->pipelineCacheData();
    CHECK(device->loadPipelineCache(data.data(), data.size(), &error));
    auto renderer = Renderer::create(*device, {.width = 16, .height = 16}, &error);
    REQUIRE_MESSAGE(renderer != nullptr, error);
    renderer->renderFrame({}, false);
    CHECK(device->pipelineStats().created == 0);
}
