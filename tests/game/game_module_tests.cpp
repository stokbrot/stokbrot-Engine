#include "stok/core/version.hpp"
#include "stok/game/game_module.hpp"

#include <doctest/doctest.h>

#include <cstring>
#include <string>

// Task 8.2 (decision 061): the checks a game module goes through before the engine runs any of its code, and the real fps_game module.

namespace {

stok::GameModuleApi goodApi() {
    return {sizeof(stok::GameModuleApi), stok::GAME_MODULE_API_VERSION, "test_module", STOK_ENGINE_VERSION, STOK_MODULE_BUILD_CONFIG, nullptr, nullptr,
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

TEST_CASE("GameModule: a table from another API version, size or build is refused with the reason") {
    stok::GameModuleApi api = goodApi();
    api.apiVersion = stok::GAME_MODULE_API_VERSION + 1;
    CHECK(refusal(api).find("API version") != std::string::npos);

    api = goodApi();
    api.structSize = 4; // malformed: even the version cannot be trusted
    CHECK(refusal(api).find("malformed") != std::string::npos);

    api = goodApi();
    api.structSize = sizeof(stok::GameModuleApi) - 8; // an older, smaller table of the same API version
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
    CHECK(module->componentCount() == 1);
    CHECK(types.find("fps_game.Health") != nullptr);

    stok::World world;
    CHECK(module->registerSystems(world, &error));
    REQUIRE(module->systemCount() == 1);
    CHECK(module->systems()[0].first == stok::Stage::PostSimulation);
    CHECK(module->systems()[0].second == "fps_game.clamp_health");

    // registering the same module into the same world again is refused (duplicate system name), not silently doubled
    stok::GameModule::open(STOK_TEST_FPS_GAME_MODULE, &error)->registerSystems(world, &error);
    CHECK_FALSE(error.empty());
}
#endif
