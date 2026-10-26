// GPU particles (Task 11.6, decision 097): a pool on the GPU is emitted into, simulated and drawn after the opaque scene. With no emitter nothing is
// created and the picture is the plain one, the alive count matches the emitter maths exactly (equal lifetimes), a frame sequence is deterministic,
// a full pool drops what does not fit, the debug view runs by itself, and the effects of a project are read from project://particles.
#include "stok/core/frame_stats.hpp"
#include "stok/core/image.hpp"
#include "stok/core/vfs.hpp"
#include "stok/game/particle_library.hpp"
#include "stok/gpu/gpu_device.hpp"
#include "stok/render/camera.hpp"
#include "stok/render/renderer.hpp"
#include "stok/render/test_scene.hpp"

#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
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
        path = fs::temp_directory_path() / ("stok_particle_test_" + std::to_string(counter++) + "_" +
                                            std::to_string(fs::file_time_type::clock::now().time_since_epoch().count()));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

constexpr uint32_t WIDTH = 160;
constexpr uint32_t HEIGHT = 90;
constexpr float STEP = 1.0f / 60.0f;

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
        renderer = Renderer::create(*device, {.width = WIDTH, .height = HEIGHT, .vfs = &vfs}, &error);
        REQUIRE_MESSAGE(renderer != nullptr, error);
    }
    ImageRgba8 capture() {
        ImageRgba8 image;
        std::string error;
        REQUIRE_MESSAGE(renderer->readLastCapture(&image, &error), error);
        return image;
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

RenderView viewOf(const TestScene &test, std::span<const RenderParticleEmitter> emitters, bool enabled) {
    RenderView view{.clearColor = {0.0f, 0.0f, 0.0f, 1.0f}};
    const glm::mat4 viewProjection = cameraViewProjection(test.camera, static_cast<float>(WIDTH) / HEIGHT);
    std::memcpy(view.list.camera.viewProjection, &viewProjection[0][0], 16 * sizeof(float));
    std::copy(&test.camera.position[0], &test.camera.position[0] + 3, view.list.camera.position);
    std::copy(test.ambient, test.ambient + 3, view.list.ambient);
    view.list.draws = test.draws;
    view.list.lights = test.lights;
    view.list.particles = emitters;
    view.particles = enabled;
    view.particleDeltaSeconds = STEP;
    return view;
}

int maxDifference(const ImageRgba8 &a, const ImageRgba8 &b) {
    REQUIRE(a.pixels.size() == b.pixels.size());
    int worst = 0;
    for (size_t i = 0; i < a.pixels.size(); ++i) {
        worst = std::max(worst, std::abs(static_cast<int>(a.pixels[i]) - static_cast<int>(b.pixels[i])));
    }
    return worst;
}

// frames of the same view; the last one is captured
void run(Renderer &renderer, const RenderView &view, int frames) {
    for (int i = 0; i < frames; ++i) {
        renderer.renderFrame(view, i == frames - 1);
    }
}

} // namespace

TEST_CASE("Particles: with no emitter or the cvar off nothing is created and the picture is the plain one") {
    CleanRun clean;
    Scene scene;
    std::string error;
    TestScene test;
    REQUIRE_MESSAGE(buildTestScene(*scene.renderer, "particles", &test, &error), error);
    REQUIRE(test.particles.size() == 3);
    run(*scene.renderer, viewOf(test, {}, true), 3); // on, but nobody emits
    const ImageRgba8 plain = scene.capture();
    nlohmann::json counters = scene.stats();
    CHECK(counters["render.particles.created"] == 0);
    CHECK(counters["render.particles.bytes"] == 0);
    run(*scene.renderer, viewOf(test, test.particles, false), 3); // emitters, but render.particles is off
    CHECK(maxDifference(plain, scene.capture()) == 0);
    counters = scene.stats();
    CHECK(counters["render.particles.created"] == 0);
    CHECK(counters["render.particles.active"] == 0);
    CHECK(counters["render.particles.effects"] == 3);
}

TEST_CASE("Particles: the alive count is what the emitter maths says") {
    CleanRun clean;
    Scene scene;
    std::string error;
    TestScene test;
    REQUIRE_MESSAGE(buildTestScene(*scene.renderer, "particles", &test, &error), error);
    const RenderView view = viewOf(test, test.particles, true);
    int checked = 0;
    for (int frame = 1; frame <= 150; ++frame) {
        scene.renderer->renderFrame(view, frame == 150);
        if (frame % 25 == 0) {
            const nlohmann::json counters = scene.stats(); // the GPU counts of two frames ago against the model's count for that frame
            CHECK(counters["render.particles.created"] == 1);
            CHECK(counters["render.particles.emitters"] == 3);
            const int64_t expected = counters["render.particles.expected"];
            CHECK(expected > 0);
            CHECK(counters["render.particles.alive"] == expected);
            CHECK(counters["render.particles.dropped"] == 0);
            ++checked;
        }
    }
    CHECK(checked == 6);
    CHECK(scene.stats()["render.particles.spawnedTotal"].get<int64_t>() > 300);
    CHECK(scene.stats()["render.particles.bytes"].get<int64_t>() > 0);
}

TEST_CASE("Particles: the same frames give the same picture") {
    CleanRun clean;
    ImageRgba8 first, second, without;
    {
        ImageRgba8 *outs[2] = {&first, &second};
        for (ImageRgba8 *out : outs) {
            Scene scene;
            std::string error;
            TestScene test;
            REQUIRE_MESSAGE(buildTestScene(*scene.renderer, "particles", &test, &error), error);
            run(*scene.renderer, viewOf(test, test.particles, true), 40);
            *out = scene.capture();
        }
    }
    CHECK(maxDifference(first, second) == 0);
    Scene scene;
    std::string error;
    TestScene test;
    REQUIRE_MESSAGE(buildTestScene(*scene.renderer, "particles", &test, &error), error);
    run(*scene.renderer, viewOf(test, {}, true), 3);
    without = scene.capture();
    CHECK(maxDifference(first, without) > 20); // the particles are in the picture
}

TEST_CASE("Particles: a pool that is full drops what does not fit") {
    CleanRun clean;
    Scene scene;
    std::string error;
    TestScene test;
    REQUIRE_MESSAGE(buildTestScene(*scene.renderer, "particles", &test, &error), error);
    RenderView view = viewOf(test, test.particles, true);
    view.particleCapacity = 64;
    run(*scene.renderer, view, 60);
    const nlohmann::json counters = scene.stats();
    CHECK(counters["render.particles.capacity"] == 64);
    CHECK(counters["render.particles.alive"].get<int64_t>() <= 64);
    CHECK(counters["render.particles.dropped"].get<int64_t>() > 0);
}

TEST_CASE("Particles: an emitter of an unknown effect makes nothing and the table can be replaced") {
    CleanRun clean;
    Scene scene;
    std::string error;
    TestScene test;
    REQUIRE_MESSAGE(buildTestScene(*scene.renderer, "particles", &test, &error), error);
    std::vector<RenderParticleEmitter> lost = test.particles;
    for (RenderParticleEmitter &e : lost) {
        e.effect = 99;
    }
    run(*scene.renderer, viewOf(test, lost, true), 20);
    CHECK(scene.stats()["render.particles.spawnedTotal"] == 0);
    scene.renderer->setParticleEffects({}); // no effects at all: the emitters name nothing
    run(*scene.renderer, viewOf(test, test.particles, true), 20);
    CHECK(scene.stats()["render.particles.effects"] == 0);
    CHECK(scene.stats()["render.particles.spawnedTotal"] == 0);
    scene.renderer->setParticleEffects(test.particleEffects);
    run(*scene.renderer, viewOf(test, test.particles, true), 20);
    CHECK(scene.stats()["render.particles.spawnedTotal"].get<int64_t>() > 0);
}

TEST_CASE("Particles: the debug view runs by itself and has its name") {
    CleanRun clean;
    Scene scene;
    std::string error;
    TestScene test;
    REQUIRE_MESSAGE(buildTestScene(*scene.renderer, "particles", &test, &error), error);
    RenderView view = viewOf(test, test.particles, false);
    view.debugView = DebugView::Particles;
    run(*scene.renderer, view, 30);
    const ImageRgba8 image = scene.capture();
    const nlohmann::json counters = scene.stats();
    CHECK(counters["render.particles.created"] == 1);
    CHECK(counters["render.particles.alive"].get<int64_t>() > 0);
    CHECK(std::string(debugViewName(DebugView::Particles)) == "particles");
    DebugView parsed = DebugView::None;
    CHECK(parseDebugView("particles", &parsed, nullptr));
    CHECK(parsed == DebugView::Particles);
    bool varies = false;
    for (size_t i = 4; i + 2 < image.pixels.size() && !varies; i += 4) {
        varies = image.pixels[i] != image.pixels[0] || image.pixels[i + 1] != image.pixels[1] || image.pixels[i + 2] != image.pixels[2];
    }
    CHECK(varies);
}

TEST_CASE("Particles: the pool empties when the emitters are gone") {
    CleanRun clean;
    Scene scene;
    std::string error;
    TestScene test;
    REQUIRE_MESSAGE(buildTestScene(*scene.renderer, "particles", &test, &error), error);
    run(*scene.renderer, viewOf(test, test.particles, true), 30);
    CHECK(scene.stats()["render.particles.alive"].get<int64_t>() > 0);
    run(*scene.renderer, viewOf(test, {}, true), 200); // longer than the longest life (2 s = 120 frames)
    CHECK(scene.stats()["render.particles.alive"] == 0);
}

TEST_CASE("Particle library: effects are read from project://particles, defaults fill the gaps, a broken file keeps the last good data") {
    TempDir project;
    fs::create_directories(project.path / "particles");
    const auto write = [&](const char *name, const std::string &text, int secondsAhead) {
        const fs::path file = project.path / "particles" / name;
        {
            std::ofstream out(file, std::ios::binary | std::ios::trunc);
            out << text;
        }
        fs::last_write_time(file, fs::file_time_type::clock::now() + std::chrono::seconds(secondsAhead));
    };
    write("puff.json", R"({"$type": "stok.ParticleEffect", "rate": 25.5, "lifetimeMin": 1.5, "lifetimeMax": 2.5, "color0": [1, 0.5, 0.25, 0.75]})", 0);
    write("flash.json", R"({"$type": "stok.ParticleEffect", "additive": true, "burst": 9})", 0);
    Vfs vfs;
    std::string error;
    REQUIRE_MESSAGE(vfs.mountFolder("project", project.path, 0, true, &error), error);
    ParticleLibrary library(vfs);
    library.setPollInterval(0);
    CHECK(library.poll(true));
    REQUIRE(library.effects().size() == 2);
    CHECK(library.effects()[0].name == "flash"); // alphabetical
    CHECK(library.effects()[0].data.additive);
    CHECK(library.effects()[0].data.burst == 9);
    CHECK(library.effects()[0].data.lifetimeMax == doctest::Approx(1.0f)); // the default
    CHECK(library.find("puff") == 1);
    CHECK(library.find("nothing") == -1);
    const ParticleEffectData &puff = library.effects()[1].data;
    CHECK(puff.rate == doctest::Approx(25.5f));
    CHECK(puff.lifetimeMin == doctest::Approx(1.5f));
    CHECK(puff.lifetimeMax == doctest::Approx(2.5f));
    CHECK(puff.color0.y == doctest::Approx(0.5f));
    CHECK(puff.color0.a == doctest::Approx(0.75f));
    const uint64_t version = library.version();
    CHECK_FALSE(library.poll(true)); // nothing changed

    write("puff.json", R"({"$type": "stok.ParticleEffect", "rate": 80, "lifetimeMin": 1, "lifetimeMax": 1})", 5);
    CHECK(library.poll(true));
    CHECK(library.version() > version);
    CHECK(library.effects()[1].data.rate == doctest::Approx(80.0f));

    write("puff.json", R"({"$type": "stok.ParticleEffect", "rate": "fast"})", 10);
    library.poll(true);
    CHECK(library.effects()[1].data.rate == doctest::Approx(80.0f)); // the last good data
    CHECK(library.errors().size() == 1);

    write("sparks.json", R"({"$type": "stok.ParticleEffect", "stretch": 0.1})", 10);
    CHECK(library.poll(true));
    CHECK(library.effects().size() == 3);
    CHECK(library.find("sparks") == 2);
}

TEST_CASE("Particle library: a project without the folder has no effects") {
    TempDir project;
    Vfs vfs;
    std::string error;
    REQUIRE_MESSAGE(vfs.mountFolder("project", project.path, 0, true, &error), error);
    ParticleLibrary library(vfs);
    CHECK_FALSE(library.poll(true));
    CHECK(library.effects().empty());
}
