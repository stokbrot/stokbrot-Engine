// Task 4.7: a component defined in the game project (projects/fps_game/code) shows up in saved scenes, and a build that does not know it
// (the plain player) keeps it unchanged.
#include "fps_game/components.hpp"
#include "stok/scene/components.hpp"
#include "stok/scene/reflection.hpp"
#include "stok/scene/serialization.hpp"

#include <doctest/doctest.h>

#include <string>

using namespace stok;

namespace {

Entity addTarget(World &world, float current, float max) {
    const Entity e = world.create();
    world.registry().emplace<Name>(e, Name{"Target dummy"});
    world.registry().emplace<Transform>(e, Transform{.position = {1, 2, 3}});
    world.registry().emplace<fps_game::Health>(e, fps_game::Health{current, max});
    return e;
}

} // namespace

TEST_CASE("Game component: fps_game.Health is registered with its fields and ranges") {
    TypeRegistry registry;
    registerBuiltinComponents(registry);
    fps_game::registerComponents(registry);
    CHECK(registry.errors().empty());
    const ComponentInfo *health = registry.find("fps_game.Health");
    REQUIRE(health != nullptr);
    REQUIRE(health->fields.size() == 2);
    CHECK(health->findField("current")->type == FieldType::Float);
    CHECK(health->findField("max")->min == 1.0);
    CHECK(health->findField("max")->max == 10000.0);
}

TEST_CASE("Game component: it is saved, loaded back and saved again with the same bytes") {
    TypeRegistry registry;
    registerBuiltinComponents(registry);
    fps_game::registerComponents(registry);
    World world;
    addTarget(world, 42.5f, 150.0f);
    const std::string text = saveSceneToString(world, registry);
    CHECK(text.find("\"fps_game.Health\"") != std::string::npos);
    CHECK(text.find("\"current\": 42.5") != std::string::npos);
    CHECK(text.find("\"max\": 150.0") != std::string::npos);

    World loaded;
    std::string error;
    SceneLoadResult result;
    REQUIRE_MESSAGE(loadSceneFromString(loaded, registry, text, "game.scene", {}, &result, &error), error);
    REQUIRE(result.entities.size() == 1);
    const fps_game::Health &health = loaded.registry().get<fps_game::Health>(result.entities[0]);
    CHECK(health.current == 42.5f);
    CHECK(health.max == 150.0f);
    CHECK(saveSceneToString(loaded, registry) == text);
}

TEST_CASE("Game component: a build without the game keeps the component untouched, and the game build reads it back") {
    TypeRegistry game;
    registerBuiltinComponents(game);
    fps_game::registerComponents(game);
    World source;
    addTarget(source, 7.0f, 99.0f);
    const std::string original = saveSceneToString(source, game);

    TypeRegistry plain;
    registerBuiltinComponents(plain);
    World world;
    std::string error;
    SceneLoadResult result;
    REQUIRE_MESSAGE(loadSceneFromString(world, plain, original, "plain.scene", {}, &result, &error), error);
    CHECK(result.unknownComponents == 1);
    CHECK(world.registry().try_get<fps_game::Health>(result.entities[0]) == nullptr);
    CHECK(saveSceneToString(world, plain) == original); // the plain player's re-save is the same file

    World again;
    REQUIRE_MESSAGE(loadSceneFromString(again, game, saveSceneToString(world, plain), "again.scene", {}, &result, &error), error);
    CHECK(again.registry().get<fps_game::Health>(result.entities[0]).current == 7.0f);
}

TEST_CASE("Game component: a value outside the registered range is refused with entity, component and field") {
    TypeRegistry game;
    registerBuiltinComponents(game);
    fps_game::registerComponents(game);
    World source;
    addTarget(source, 7.0f, 99.0f);
    std::string text = saveSceneToString(source, game);
    const size_t at = text.find("\"max\": 99.0");
    REQUIRE(at != std::string::npos);
    text.replace(at, std::string("\"max\": 99.0").size(), "\"max\": 0.0");

    World world;
    std::string error;
    CHECK_FALSE(loadSceneFromString(world, game, text, "game.scene", {}, nullptr, &error));
    CHECK(error.find("fps_game.Health") != std::string::npos);
    CHECK(error.find("max") != std::string::npos);
    CHECK(world.stats().entities == 0);
}
