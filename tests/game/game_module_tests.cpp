#include "stok/core/frame_stats.hpp"
#include "stok/core/version.hpp"
#include "stok/game/game_module.hpp"

#include <doctest/doctest.h>

#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

// Task 8.2 (decision 061): the checks a game module goes through before the engine runs any of its
// code, and the real fps_game module.

namespace {

stok::GameModuleApi goodApi() {
    return {sizeof(stok::GameModuleApi),
            stok::GAME_MODULE_API_VERSION,
            "test_module",
            STOK_ENGINE_VERSION,
            STOK_MODULE_BUILD_CONFIG,
            nullptr,
            nullptr,
            nullptr};
}

std::string refusal(const stok::GameModuleApi &api) {
    std::string error;
    CHECK_FALSE(stok::validateGameModuleApi(api, &error));
    return error;
}

} // namespace

TEST_CASE("GameModule: a table built for this engine is accepted") {
    std::string error;
    CHECK(stok::validateGameModuleApi(goodApi(), &error));
    CHECK(std::strcmp(stok::engineBuildConfig(), STOK_MODULE_BUILD_CONFIG) == 0);
}

TEST_CASE(
    "GameModule: a table from another API version, size or build is refused with the reason") {
    stok::GameModuleApi api = goodApi();
    api.apiVersion = stok::GAME_MODULE_API_VERSION + 1;
    CHECK(refusal(api).find("API version") != std::string::npos);

    api = goodApi();
    api.structSize = 4; // malformed: even the version cannot be trusted
    CHECK(refusal(api).find("malformed") != std::string::npos);

    api = goodApi();
    api.structSize =
        sizeof(stok::GameModuleApi) - 8; // an older, smaller table of the same API version
    CHECK(refusal(api).find("too small") != std::string::npos);

    api = goodApi();
    api.name = "bad name!";
    CHECK(refusal(api).find("name") != std::string::npos);

    api = goodApi();
    api.name = nullptr;
    CHECK(refusal(api).find("name") != std::string::npos);

    api = goodApi();
    api.buildConfig = std::strcmp(STOK_MODULE_BUILD_CONFIG, "release") == 0 ? "debug" : "release";
    CHECK(refusal(api).find("configuration") != std::string::npos);
}

TEST_CASE("GameModule: engine versions must be compatible") {
    // the engine is 0.x here: major.minor must be equal, the patch level never matters
    stok::GameModuleApi api = goodApi();
    api.engineVersion = "0.2.99";
    const std::string engine = stok::engineVersion();
    const bool engineIsZeroTwo = engine.rfind("0.2.", 0) == 0;
    std::string error;
    CHECK(stok::validateGameModuleApi(api, &error) == engineIsZeroTwo);

    api.engineVersion = "7.0.0";
    CHECK(refusal(api).find("built against engine 7.0.0") != std::string::npos);
    api.engineVersion = "banana";
    CHECK(refusal(api).find("major.minor.patch") != std::string::npos);
    api.engineVersion = nullptr;
    CHECK(refusal(api).find("engine version") != std::string::npos);
}

TEST_CASE("GameModule: open refuses a missing file and a library that is no game module") {
    std::string error;
    CHECK(stok::GameModule::open("this/does/not/exist.dll", &error) == nullptr);
    CHECK(error.find("exist.dll") != std::string::npos);

#ifdef STOK_TEST_NOT_A_MODULE
    error.clear();
    CHECK(stok::GameModule::open(STOK_TEST_NOT_A_MODULE, &error) == nullptr);
    CHECK(error.find("stokGetGameModule") != std::string::npos);
#endif
}

#ifdef STOK_TEST_FPS_GAME_MODULE
TEST_CASE("GameModule: the fps_game module registers its component and its system") {
    std::string error;
    auto module = stok::GameModule::open(STOK_TEST_FPS_GAME_MODULE, &error);
    REQUIRE_MESSAGE(module != nullptr, error);
    CHECK(module->name() == "fps_game");

    stok::TypeRegistry types;
    CHECK(module->registerTypes(types, &error));
    CHECK(
        module->componentCount() ==
        10); // Health, Door, Button, Trigger, Mover, RayProbe, Weapon, Enemy, Waypoint, CoverPoint
    CHECK(types.find("fps_game.Health") != nullptr);

    stok::World world;
    CHECK(module->registerSystems(world, &error));
    REQUIRE(module->systemCount() ==
            12); // level_handlers, movers, triggers, doors, buttons, ray_probes, hud, menu, weapon,
                 // enemy_ai, objective, clamp_health
    CHECK(module->systems().back().first == stok::Stage::PostSimulation);
    CHECK(module->systems().back().second == "fps_game.clamp_health");

    // registering the same module into the same world again is refused (duplicate system name), not
    // silently doubled
    stok::GameModule::open(STOK_TEST_FPS_GAME_MODULE, &error)->registerSystems(world, &error);
    CHECK_FALSE(error.empty());
}
#endif

#if defined(STOK_TEST_RELOAD_V1) && defined(STOK_TEST_RELOAD_V2) && defined(STOK_TEST_NOT_A_MODULE)
namespace {

namespace fs = std::filesystem;

// A scratch folder holding "reload_probe.dll", the file a build would overwrite; the host's copies
// go into a sibling folder.
struct ReloadFixture {
    fs::path root;
    fs::path file;
    stok::TypeRegistry types;
    stok::World world;

    ReloadFixture() {
        root = fs::temp_directory_path() /
               ("stok_reload_test_" +
                std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(root);
        file = root / "reload_probe.dll";
        put(STOK_TEST_RELOAD_V1);
    }
    ~ReloadFixture() {
        std::error_code ec;
        fs::remove_all(
            root, ec); // the loaded copies are locked by the process; what cannot go stays in temp
    }
    // what a build does: overwrite the module file (the original is never loaded, so this works
    // while the module runs)
    void put(const char *source) {
        std::error_code ec;
        fs::copy_file(source, file, fs::copy_options::overwrite_existing, ec);
        REQUIRE_MESSAGE(!ec, ec.message());
    }
    int64_t value(stok::Entity entity) {
        const stok::ComponentInfo *info = types.find("reload_probe.Counter");
        REQUIRE(info != nullptr);
        const stok::FieldInfo *field = info->findField("value");
        REQUIRE(field != nullptr);
        return std::get<int64_t>(field->get(info->getConst(world.registry(), entity)));
    }
    void set(stok::Entity entity, int64_t v) {
        const stok::ComponentInfo *info = types.find("reload_probe.Counter");
        REQUIRE(info != nullptr);
        info->add(world.registry(), entity);
        std::string error;
        CHECK(info->findField("value")->set(info->get(world.registry(), entity),
                                            stok::FieldValue{v}, &error));
    }
};

} // namespace

TEST_CASE("GameModuleHost: loads from a copy, and the original can be overwritten while the module "
          "runs") {
    ReloadFixture f;
    stok::GameModuleHost host(f.file, f.root / "shadow");
    std::string error;
    REQUIRE_MESSAGE(host.load(f.types, f.world, &error), error);
    REQUIRE(host.module() != nullptr);
    CHECK(host.module()->name() == "reload_probe");
    CHECK(host.module()->path() != f.file); // the copy is loaded, not the original

    const stok::Entity e = f.world.create();
    f.set(e, 0);
    f.world.runFixedTick(0.01);
    CHECK(f.value(e) == 1);

    f.put(STOK_TEST_RELOAD_V2); // would fail for a loaded original: the OS locks a loaded DLL
}

TEST_CASE("GameModuleHost: reload keeps entities and component values and swaps the code") {
    ReloadFixture f;
    stok::GameModuleHost host(f.file, f.root / "shadow");
    std::string error;
    REQUIRE_MESSAGE(host.load(f.types, f.world, &error), error);
    const stok::Entity e = f.world.create();
    f.set(e, 7);
    f.world.runFixedTick(0.01);
    CHECK(f.value(e) == 8); // variant 1 adds 1 per tick
    CHECK(f.types.find("reload_probe.Counter")->findField("legacy") != nullptr);

    f.put(STOK_TEST_RELOAD_V2);
    REQUIRE_MESSAGE(host.reload(f.types, f.world, &error), error);
    CHECK(f.world.valid(e));
    CHECK(f.value(e) == 8); // kept across the reload
    const stok::ComponentInfo *info = f.types.find("reload_probe.Counter");
    REQUIRE(info != nullptr);
    CHECK(info->findField("legacy") == nullptr); // the field the new build dropped is gone
    REQUIRE(info->findField("bonus") != nullptr);
    CHECK(std::get<float>(info->findField("bonus")->get(info->getConst(f.world.registry(), e))) ==
          doctest::Approx(5.0f)); // new field: default

    f.world.runFixedTick(0.01);
    CHECK(f.value(e) ==
          18); // variant 2 adds 10, and only one system runs (the old one is removed, not doubled)
    CHECK(f.world.systemNames(stok::Stage::PostSimulation).size() == 1);

    stok::FrameStats stats;
    host.publishStats(stats);
    CHECK(stats.counters().at("game.module.reloads") == 1);
}

TEST_CASE("GameModuleHost: a reload to a file that is no module keeps the old module working") {
    ReloadFixture f;
    stok::GameModuleHost host(f.file, f.root / "shadow");
    std::string error;
    REQUIRE_MESSAGE(host.load(f.types, f.world, &error), error);
    const stok::Entity e = f.world.create();
    f.set(e, 3);

    f.put(STOK_TEST_NOT_A_MODULE);
    CHECK_FALSE(host.reload(f.types, f.world, &error));
    CHECK(error.find("stokGetGameModule") != std::string::npos);
    REQUIRE(host.module() != nullptr);
    CHECK(host.module()->name() == "reload_probe");
    f.world.runFixedTick(0.01);
    CHECK(f.value(e) == 4); // the old module still ticks
}
#endif

#if defined(STOK_TEST_RELOAD_V1) && defined(STOK_TEST_RELOAD_V2)
TEST_CASE(
    "GameModuleHost: changed waits for the file to settle and does not retry a failed version") {
    ReloadFixture f;
    stok::GameModuleHost host(f.file, f.root / "shadow");
    std::string error;
    REQUIRE_MESSAGE(host.load(f.types, f.world, &error), error);
    const auto wait = [] { std::this_thread::sleep_for(std::chrono::milliseconds(300)); };

    CHECK_FALSE(host.changed()); // nothing changed
    f.put(STOK_TEST_RELOAD_V2);
    wait();
    CHECK_FALSE(host.changed()); // seen for the first time: it may still be being written
    wait();
    CHECK(host.changed()); // the same signature twice in a row
    CHECK(host.reload(f.types, f.world, &error));
    wait();
    CHECK_FALSE(host.changed()); // loaded: equal again

    // a garbage file fails once and is then left alone until it changes again
    {
        std::ofstream out(f.file, std::ios::binary | std::ios::trunc);
        out << "garbage";
    }
    wait();
    host.changed();
    wait();
    CHECK(host.changed());
    CHECK_FALSE(host.reload(f.types, f.world, &error));
    wait();
    CHECK_FALSE(host.changed()); // the failed version is not tried again
    f.put(STOK_TEST_RELOAD_V1);  // a new version of the file: tried again
    wait();
    host.changed();
    wait();
    CHECK(host.changed());
}
#endif
