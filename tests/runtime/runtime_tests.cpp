// Task 4.3b: entities -> render list. A GUID that cannot be loaded draws the fallback cube of the asset manager, which is all these tests need.
#include "stok/asset/asset_manager.hpp"
#include "stok/core/vfs.hpp"
#include "stok/gpu/gpu_device.hpp"
#include "stok/runtime/scene_runtime.hpp"
#include "stok/scene/components.hpp"
#include "stok/scene/transform.hpp"

#include <doctest/doctest.h>
#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <atomic>
#include <filesystem>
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
        path = fs::temp_directory_path() / ("stok_runtime_test_" + std::to_string(counter++) + "_" +
                                            std::to_string(fs::file_time_type::clock::now().time_since_epoch().count()));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

struct Fixture {
    TempDir cache;
    Vfs vfs;
    std::unique_ptr<GpuDevice> device;
    std::unique_ptr<Renderer> renderer;
    std::unique_ptr<AssetManager> assets;
    World world;
    std::unique_ptr<SceneRuntime> runtime;
    static constexpr uint32_t WIDTH = 128, HEIGHT = 96;

    Fixture() {
        std::string error;
        REQUIRE_MESSAGE(vfs.mountFolder("engine", STOK_TEST_ENGINE_ASSETS, 0, false, &error), error);
        REQUIRE_MESSAGE(vfs.mountFolder("cache", cache.path, 0, true, &error), error);
        device = GpuDevice::create({}, &error);
        REQUIRE_MESSAGE(device != nullptr, error);
        renderer = Renderer::create(*device, {.width = WIDTH, .height = HEIGHT, .vfs = &vfs}, &error);
        REQUIRE_MESSAGE(renderer != nullptr, error);
        assets = std::make_unique<AssetManager>(*renderer, vfs);
        runtime = std::make_unique<SceneRuntime>(world, *assets);
        runtime->install();
        runtime->setAspect(static_cast<float>(WIDTH) / static_cast<float>(HEIGHT));
    }
    ~Fixture() {
        runtime.reset(); // the model references go before the asset manager
        assets.reset();
        renderer.reset();
        device.reset();
    }

    Entity addCube(const glm::vec3 &position, Entity parent = entt::null) {
        const Entity e = world.create();
        world.registry().emplace<Transform>(e, Transform{.position = position});
        world.registry().emplace<MeshRenderer>(e, MeshRenderer{.model = Guid::generate()});
        if (parent != entt::null) {
            REQUIRE(setParent(world, e, parent));
        }
        return e;
    }
    Entity addCamera(const glm::vec3 &position) {
        const Entity e = world.create();
        world.registry().emplace<Transform>(e, Transform{.position = position});
        world.registry().emplace<CameraComponent>(e);
        return e;
    }

    // non-black pixels in the left and the right half of the picture
    void render(int64_t *left, int64_t *right) {
        RenderView view{.clearColor = {0.0f, 0.0f, 0.0f, 1.0f}, .debugView = DebugView::BaseColor};
        view.list = runtime->renderList();
        renderer->renderFrame(view, true);
        ImageRgba8 picture;
        std::string error;
        REQUIRE_MESSAGE(renderer->readLastCapture(&picture, &error), error);
        *left = *right = 0;
        for (uint32_t y = 0; y < HEIGHT; ++y) {
            for (uint32_t x = 0; x < WIDTH; ++x) {
                const uint8_t *p = picture.pixel(x, y);
                if (p[0] + p[1] + p[2] > 0) {
                    ++(x < WIDTH / 2 ? *left : *right);
                }
            }
        }
    }

    std::vector<float> sortedDrawX() const {
        const RenderList &list = runtime->renderList();
        std::vector<float> xs;
        for (const MeshDraw &draw : list.draws) {
            xs.push_back(draw.model[12]);
        }
        std::sort(xs.begin(), xs.end());
        return xs;
    }
};

} // namespace

TEST_CASE("Runtime: moving a parent moves its child in the render list and in the picture") {
    CleanRun clean;
    Fixture f;
    f.addCamera({0, 0, 5});
    const Entity parent = f.addCube({-0.5f, 0, 0});
    f.addCube({1.0f, 0, 0}, parent);
    f.world.runFixedTick(1.0 / 60.0);
    f.world.runFrame(1.0 / 60.0, 1.0);

    REQUIRE(f.runtime->renderList().draws.size() == 2);
    CHECK(f.runtime->stats().renderers == 2);
    std::vector<float> xs = f.sortedDrawX();
    CHECK(xs[0] == doctest::Approx(-0.5f));
    CHECK(xs[1] == doctest::Approx(0.5f));
    int64_t left = 0, right = 0;
    f.render(&left, &right);
    CHECK(left > 100);
    CHECK(right > 100);

    f.world.registry().get<Transform>(parent).position.x = -1.5f; // the child follows: now at -0.5, left of the middle
    f.world.runFixedTick(1.0 / 60.0);
    f.world.runFrame(1.0 / 60.0, 1.0);
    xs = f.sortedDrawX();
    REQUIRE(xs.size() == 2);
    CHECK(xs[0] == doctest::Approx(-1.5f));
    CHECK(xs[1] == doctest::Approx(-0.5f));
    f.render(&left, &right);
    CHECK(left > 100);
    CHECK(right == 0);
}

TEST_CASE("Runtime: draws are interpolated between the last two ticks and keep the previous matrix") {
    CleanRun clean;
    Fixture f;
    f.addCamera({0, 0, 5});
    const Entity cube = f.addCube({0, 0, 0});
    f.world.runFixedTick(0.1); // settles: previous = world = 0
    f.world.registry().get<Transform>(cube).position.x = 2.0f;
    f.world.runFixedTick(0.1); // previous 0, world 2

    for (const double alpha : {0.0, 0.5, 1.0}) {
        f.world.runFrame(0.016, alpha);
        REQUIRE(f.runtime->renderList().draws.size() == 1);
        CHECK(f.runtime->renderList().draws[0].model[12] == doctest::Approx(static_cast<float>(2.0 * alpha)));
        CHECK(f.runtime->renderList().draws[0].previousModel[12] == doctest::Approx(0.0f));
    }
}

TEST_CASE("Runtime: lights, the active camera and the model references") {
    CleanRun clean;
    Fixture f;
    const Entity camera = f.addCamera({0, 0, 5});
    const Entity light = f.world.create();
    f.world.registry().emplace<Transform>(light, Transform{.position = {1, 2, 3}});
    f.world.registry().emplace<LightComponent>(light, LightComponent{.kind = LightKind::Directional, .intensity = 3.0f});
    const Entity cube = f.addCube({0, 0, 0});
    f.world.runFrame(0.016, 0.0);

    const RenderList &list = f.runtime->renderList();
    REQUIRE(list.lights.size() == 1);
    CHECK(list.lights[0].type == LightType::Directional);
    CHECK(list.lights[0].position[0] == doctest::Approx(1.0f));
    CHECK(list.lights[0].direction[2] == doctest::Approx(-1.0f)); // looks down -Z
    CHECK(list.lights[0].intensity == doctest::Approx(3.0f));
    CHECK(f.runtime->stats().resolved == 1);
    f.world.runFrame(0.016, 0.0);
    CHECK(f.runtime->stats().resolved == 1); // not resolved again every frame

    // the camera: the origin is straight ahead, so it lands in the middle of the clip space, inside the depth range
    const glm::mat4 vp = glm::make_mat4(list.camera.viewProjection);
    const glm::vec4 clip = vp * glm::vec4(0, 0, 0, 1);
    CHECK(clip.x / clip.w == doctest::Approx(0.0f).epsilon(1e-4));
    CHECK(clip.y / clip.w == doctest::Approx(0.0f).epsilon(1e-4));
    CHECK(clip.z / clip.w > 0.0f);
    CHECK(clip.z / clip.w < 1.0f);

    f.world.registry().get<CameraComponent>(camera).active = false;
    f.world.runFrame(0.016, 0.0);
    CHECK(f.runtime->renderList().camera.viewProjection[0] == 1.0f); // no active camera: identity

    f.world.registry().remove<MeshRenderer>(cube);
    f.world.runFrame(0.016, 0.0);
    f.world.runFrame(0.016, 0.0);
    CHECK(f.runtime->renderList().draws.empty());
}

TEST_CASE("Runtime: particle emitters go into the list with the effect index and a stable id") {
    CleanRun clean;
    Fixture f;
    f.addCamera({0, 0, 5});
    f.runtime->setParticleEffectNames({"smoke", "sparks"});
    const Entity a = f.world.create();
    f.world.registry().emplace<Transform>(a, Transform{.position = {1, 2, 3}});
    f.world.registry().emplace<ParticleEmitter>(a, ParticleEmitter{.effect = "sparks", .rateScale = 0.5f});
    const Entity unknown = f.world.create();
    f.world.registry().emplace<Transform>(unknown);
    f.world.registry().emplace<ParticleEmitter>(unknown, ParticleEmitter{.effect = "nothing"});
    const Entity spawned = f.world.create();
    f.world.registry().emplace<Transform>(spawned);
    f.world.registry().emplace<ParticleEmitter>(spawned, ParticleEmitter{.effect = "smoke", .serial = 7});
    f.world.runFrame(0.016, 0.0);
    const RenderList &list = f.runtime->renderList();
    REQUIRE(list.particles.size() == 2); // the unknown effect is left out
    CHECK(f.runtime->stats().particles == 2);
    CHECK(list.particles[0].id == 7); // a spawned effect: its own serial (bit 31 clear), sorted by id
    CHECK(list.particles[0].effect == 0);
    CHECK((list.particles[1].id & 0x80000000u) != 0); // a placed emitter: the entity
    CHECK(list.particles[1].effect == 1);
    CHECK(list.particles[1].rateScale == doctest::Approx(0.5f));
    CHECK(list.particles[1].model[12] == doctest::Approx(1.0f));
    CHECK(list.particles[1].model[14] == doctest::Approx(3.0f));
    f.runtime->setParticleEffectNames({"sparks"}); // the table changed: smoke is unknown now
    f.world.runFrame(0.016, 0.0);
    CHECK(f.runtime->renderList().particles.size() == 1);
}
