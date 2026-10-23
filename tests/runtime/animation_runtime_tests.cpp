// Task 9.4: animation in the world. test_assets/models/skinned_arm.glb is cooked into a temp cache and played through the component path
// (Animator component -> AnimationRuntime -> SkinPose -> render list). Its clip "bend" lasts 1 s; the known vertex positions are in
// tests/asset/model_importer_tests.cpp.
#include "importers/model_importer.hpp"
#include "stok/anim/animator.hpp"
#include "stok/asset/asset_manager.hpp"
#include "stok/asset/cooked_asset.hpp"
#include "stok/asset/model_asset.hpp"
#include "stok/core/frame_stats.hpp"
#include "stok/core/vfs.hpp"
#include "stok/gpu/gpu_device.hpp"
#include "stok/runtime/animation_runtime.hpp"
#include "stok/runtime/scene_runtime.hpp"
#include "stok/game/gameplay.hpp"
#include "stok/scene/components.hpp"
#include "stok/scene/transform.hpp"

#include <doctest/doctest.h>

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

const Guid ARM_GUID{0x0a0b0c0d0e0f1011ull, 0x1213141516171819ull};

struct TempDir {
    fs::path path;
    TempDir() {
        static std::atomic<int> counter{0};
        path = fs::temp_directory_path() / ("stok_anim_rt_" + std::to_string(counter++) + "_" +
                                            std::to_string(fs::file_time_type::clock::now().time_since_epoch().count()));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

void writeText(const fs::path &path, const std::string &text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

struct Fixture {
    TempDir cache;
    TempDir project;
    Vfs vfs;
    std::unique_ptr<GpuDevice> device;
    std::unique_ptr<Renderer> renderer;
    std::unique_ptr<AssetManager> assets;
    World world;
    std::unique_ptr<SceneRuntime> scene;
    std::unique_ptr<AnimationRuntime> animation;
    ModelData model;

    Fixture() {
        std::string error;
        REQUIRE_MESSAGE(vfs.mountFolder("engine", STOK_TEST_ENGINE_ASSETS, 0, false, &error), error);
        REQUIRE_MESSAGE(vfs.mountFolder("project", fs::path(STOK_TEST_ASSETS_DIR), 0, false, &error), error);
        REQUIRE_MESSAGE(vfs.mountFolder("project", project.path, 1, false, &error), error);
        REQUIRE_MESSAGE(vfs.mountFolder("cache", cache.path, 0, true, &error), error);
        REQUIRE_MESSAGE(importModel(vfs, "project://models/skinned_arm.glb", {}, &model, nullptr, &error, nullptr, ARM_GUID), error);
        CookedHeader header;
        header.type = AssetType::Model;
        header.typeVersion = cookedTypeVersion(AssetType::Model);
        header.importerVersion = cookedImporterVersion(AssetType::Model);
        header.guid = ARM_GUID;
        REQUIRE_MESSAGE(writeCookedFile(vfs, header, writeModelPayload(model), &error), error);
        device = GpuDevice::create({}, &error);
        REQUIRE_MESSAGE(device != nullptr, error);
        renderer = Renderer::create(*device, {.width = 64, .height = 48, .vfs = &vfs}, &error);
        REQUIRE_MESSAGE(renderer != nullptr, error);
        assets = std::make_unique<AssetManager>(*renderer, vfs);
        scene = std::make_unique<SceneRuntime>(world, *assets);
        scene->install();
        animation = std::make_unique<AnimationRuntime>(world, *assets, vfs);
        animation->install();
    }
    ~Fixture() {
        animation.reset();
        scene.reset();
        assets.reset();
        renderer.reset();
        device.reset();
    }

    Entity addArm(const AnimatorComponent &component) {
        const Entity e = world.create();
        world.registry().emplace<Transform>(e);
        world.registry().emplace<MeshRenderer>(e, MeshRenderer{.model = ARM_GUID});
        world.registry().emplace<AnimatorComponent>(e, component);
        return e;
    }
    void frame(double dt) {
        assets->update();
        world.runFrame(dt, 0.0);
    }
    // frames until the model is Ready and the first pose exists
    void settle(Entity e) {
        assets->finishLoading();
        for (int i = 0; i < 3 && !world.registry().all_of<SkinPose>(e); ++i) {
            frame(1.0 / 60.0);
        }
        REQUIRE(world.registry().all_of<SkinPose>(e));
    }
    glm::vec3 skinned(Entity e, float x, float y) {
        const std::vector<glm::mat4> &palette = *world.registry().get<SkinPose>(e).matrices;
        for (size_t i = 0; i < model.vertices.size(); ++i) {
            if (std::abs(model.vertices[i].position[0] - x) < 1e-5f && std::abs(model.vertices[i].position[1] - y) < 1e-5f) {
                glm::vec4 out(0.0f);
                for (int k = 0; k < 4; ++k) {
                    const ModelSkinVertex &s = model.skin[i];
                    out += s.weights[k] * (palette[s.joints[k]] * glm::vec4(model.vertices[i].position[0], model.vertices[i].position[1],
                                                                            model.vertices[i].position[2], 1.0f));
                }
                return glm::vec3(out);
            }
        }
        FAIL("no vertex at " << x << ", " << y);
        return {};
    }
};

bool nearVec(const glm::vec3 &a, const glm::vec3 &b) {
    return glm::length(a - b) < 1e-3f;
}

} // namespace

TEST_CASE("AnimationRuntime: an Animator without a controller loops the first clip and fills SkinPose") {
    Fixture f;
    const Entity arm = f.addArm({});
    f.settle(arm);
    // the first frame is the pose at t = 0: the bind pose
    CHECK(nearVec(f.skinned(arm, 0.25f, 2.0f), {0.25f, 2.0f, 0.0f}));
    CHECK(f.animation->animatorOf(arm) != nullptr);
    // half a second later (30 frames at 60 Hz): the base moved +0.5 and the tip turned 45 degrees (positions from the importer test)
    const float c = std::sqrt(0.5f);
    for (int i = 0; i < 30; ++i) {
        f.frame(1.0 / 60.0);
    }
    CHECK(f.animation->animatorOf(arm)->stateTime(0) == doctest::Approx(0.5).epsilon(0.05));
    CHECK(nearVec(f.skinned(arm, 0.25f, 2.0f), {0.5f + 0.25f * c - 1.0f * c, 1.0f + 0.25f * c + 1.0f * c, 0.0f}));
    FrameStats stats;
    f.animation->publishStats(stats);
    CHECK(stats.counters().at("anim.runtime.animators") == 1);
    CHECK(stats.counters().at("anim.updates") >= 30);
}

TEST_CASE("AnimationRuntime: speed 0 holds the first pose and a speed scales the playback") {
    Fixture f;
    const Entity still = f.addArm({.speed = 0.0f});
    const Entity fast = f.addArm({.speed = 2.0f});
    f.settle(still);
    f.settle(fast);
    for (int i = 0; i < 15; ++i) {
        f.frame(1.0 / 60.0);
    }
    CHECK(f.animation->animatorOf(still)->stateTime(0) < 0.01f);
    CHECK(f.animation->animatorOf(fast)->stateTime(0) == doctest::Approx(0.5).epsilon(0.1));
    CHECK(nearVec(f.skinned(still, 0.25f, 0.0f), {0.25f, 0.0f, 0.0f}));
}

TEST_CASE("AnimationRuntime: the render list points a skinned draw at the entity's palette") {
    Fixture f;
    const Entity arm = f.addArm({});
    f.settle(arm);
    f.frame(1.0 / 60.0);
    const RenderList &list = f.scene->renderList();
    REQUIRE(!list.draws.empty());
    const SkinPose &pose = f.world.registry().get<SkinPose>(arm);
    bool found = false;
    for (const MeshDraw &draw : list.draws) {
        if (draw.skinMatrices == &(*pose.matrices)[0][0][0]) {
            found = true;
            CHECK(draw.skinJointCount == 2);
        }
    }
    CHECK(found);
}

TEST_CASE("AnimationRuntime: a controller file drives states by parameters and publishes clip events") {
    Fixture f;
    writeText(f.project.path / "anim" / "arm.json", R"({
      "parameters": [ { "name": "go", "type": "bool" }, { "name": "poke", "type": "trigger" } ],
      "layers": [ { "name": "base", "initial": "rest",
                    "states": [ { "name": "rest", "clip": "bend", "speed": 0.0001 }, { "name": "move", "clip": "bend", "loop": false } ],
                    "transitions": [ { "from": "rest", "to": "move", "duration": 0, "conditions": [ { "parameter": "go", "compare": "isTrue" } ] } ] } ],
      "events": [ { "clip": "bend", "time": 0.25, "name": "arm.quarter" } ] })");
    const Entity arm = f.addArm({.controller = "arm"});
    f.settle(arm);
    std::vector<std::string> fired;
    auto subscription = f.world.events().subscribe<AnimationEventFired>([&](const AnimationEventFired &e) {
        CHECK(e.entity == arm);
        fired.push_back(e.name);
    });
    for (int i = 0; i < 60; ++i) {
        f.frame(1.0 / 60.0);
    }
    CHECK(fired.empty()); // still resting
    CHECK(f.animation->animatorOf(arm)->currentState(0) == "rest");
    game::setAnimBool(f.world, static_cast<game::EntityId>(arm), "go", true);
    game::setAnimFloat(f.world, static_cast<game::EntityId>(arm), "nonsense", 1.0f); // refused later with a warning, counted
    for (int i = 0; i < 40; ++i) {
        f.frame(1.0 / 60.0);
    }
    CHECK(f.animation->animatorOf(arm)->currentState(0) == "move");
    CHECK(fired == std::vector<std::string>{"arm.quarter"});
    FrameStats stats;
    f.animation->publishStats(stats);
    CHECK(stats.counters().at("anim.events") == 1);
    CHECK(stats.counters().at("anim.runtime.inputsRejected") == 1);
    CHECK(stats.counters().at("anim.transitions") >= 1);
    // the final pose is held (loop = false): the tip is at its end position
    for (int i = 0; i < 60; ++i) {
        f.frame(1.0 / 60.0);
    }
    CHECK(nearVec(f.skinned(arm, 0.25f, 2.0f), {0.0f, 1.25f, 0.0f}));
}

TEST_CASE("AnimationRuntime: a model without a skin and a broken controller warn once and leave the entity alone") {
    Fixture f;
    writeText(f.project.path / "anim" / "bad.json", "{ nope");
    const Entity broken = f.addArm({.controller = "bad"});
    const Entity cube = f.world.create();
    f.world.registry().emplace<Transform>(cube);
    f.world.registry().emplace<MeshRenderer>(cube, MeshRenderer{.model = Guid::generate()});
    f.world.registry().emplace<AnimatorComponent>(cube);
    f.assets->finishLoading();
    for (int i = 0; i < 5; ++i) {
        f.frame(1.0 / 60.0);
    }
    CHECK_FALSE(f.world.registry().all_of<SkinPose>(broken));
    CHECK_FALSE(f.world.registry().all_of<SkinPose>(cube));
    CHECK(f.animation->animatorOf(broken) == nullptr);
    FrameStats stats;
    f.animation->publishStats(stats);
    CHECK(stats.counters().at("anim.runtime.failed") == 2);
}
