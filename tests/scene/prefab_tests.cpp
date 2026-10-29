// Task 13.5 (decision 128): prefab instances and overrides.
#include "stok/scene/components.hpp"
#include "stok/scene/prefab.hpp"
#include "stok/scene/reflection.hpp"
#include "stok/scene/serialization.hpp"
#include "stok/scene/transform.hpp"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

using namespace stok;
using Json = nlohmann::json;

namespace {

Entity addEntity(World &world, const char *name, const glm::vec3 &position, Entity parent = entt::null) {
    const Entity e = world.create();
    world.registry().emplace<Name>(e, Name{name});
    world.registry().emplace<Transform>(e, Transform{.position = position});
    if (parent != entt::null) {
        REQUIRE(setParent(world, e, parent));
    }
    return e;
}

// root with two children
Entity buildCrate(World &world, float childX) {
    const Entity root = addEntity(world, "crate", {0, 0, 0});
    addEntity(world, "lid", {childX, 1, 0}, root);
    addEntity(world, "box", {0, 0, 0}, root);
    return root;
}

Entity instantiate(World &world, TypeRegistry &registry, const std::string &text, Entity parent = entt::null) {
    Entity root = entt::null;
    std::string error;
    REQUIRE_MESSAGE(instantiatePrefabFromString(world, registry, text, "test", parent, &root, &error), error);
    return root;
}

// the position of the entity called `name` below `root`
glm::vec3 positionOf(World &world, Entity root, const char *name) {
    glm::vec3 result{-999.0f};
    std::vector<Entity> stack{root};
    while (!stack.empty()) {
        const Entity e = stack.back();
        stack.pop_back();
        if (world.registry().get<Name>(e).value == name) {
            result = world.registry().get<Transform>(e).position;
        }
        for (const Entity c : childrenOf(world, e)) {
            stack.push_back(c);
        }
    }
    return result;
}

} // namespace

TEST_CASE("Prefab: an instance equal to its prefab has no overrides and merging gives the new prefab") {
    TypeRegistry registry;
    registerBuiltinComponents(registry);
    World a, b;
    const std::string oldText = savePrefabToString(a, registry, buildCrate(a, 1.0f));
    const std::string newText = savePrefabToString(b, registry, buildCrate(b, 2.0f));
    CHECK(countPrefabOverrides(oldText, oldText) == 0);

    World c;
    const std::string instanceText = savePrefabToString(c, registry, instantiate(c, registry, oldText));
    CHECK(countPrefabOverrides(oldText, instanceText) == 0);

    World d;
    std::string error;
    const std::string merged = mergePrefabOverrides(oldText, newText, instanceText, &error);
    REQUIRE_MESSAGE(!merged.empty(), error);
    const Entity root = instantiate(d, registry, merged);
    CHECK(positionOf(d, root, "lid").x == doctest::Approx(2.0f));
}

TEST_CASE("Prefab: an override is kept and fields that were not overridden take the new value") {
    TypeRegistry registry;
    registerBuiltinComponents(registry);
    World a, b;
    const std::string oldText = savePrefabToString(a, registry, buildCrate(a, 1.0f));
    const std::string newText = savePrefabToString(b, registry, buildCrate(b, 2.0f));

    World c;
    const Entity instance = instantiate(c, registry, oldText);
    c.registry().get<Transform>(instance).position = {9, 0, 0}; // override of the root
    for (const Entity e : childrenOf(c, instance)) {
        if (c.registry().get<Name>(e).value == "box") {
            c.registry().get<Transform>(e).position.y = 5.0f; // override of a child
        }
    }
    const std::string instanceText = savePrefabToString(c, registry, instance);
    CHECK(countPrefabOverrides(oldText, instanceText) == 2);

    std::string error;
    const std::string merged = mergePrefabOverrides(oldText, newText, instanceText, &error);
    REQUIRE_MESSAGE(!merged.empty(), error);
    World d;
    const Entity root = instantiate(d, registry, merged);
    CHECK(positionOf(d, root, "crate").x == doctest::Approx(9.0f));
    CHECK(positionOf(d, root, "box").y == doctest::Approx(5.0f));
    CHECK(positionOf(d, root, "lid").x == doctest::Approx(2.0f)); // from the new prefab
}

TEST_CASE("Prefab: a component added by the instance is an override") {
    TypeRegistry registry;
    registerBuiltinComponents(registry);
    World a;
    const std::string oldText = savePrefabToString(a, registry, buildCrate(a, 1.0f));

    World c;
    const Entity instance = instantiate(c, registry, oldText);
    c.registry().emplace<Static>(instance);
    const std::string instanceText = savePrefabToString(c, registry, instance);
    CHECK(countPrefabOverrides(oldText, instanceText) == 1);

    std::string error;
    const std::string merged = mergePrefabOverrides(oldText, oldText, instanceText, &error);
    REQUIRE_MESSAGE(!merged.empty(), error);
    World d;
    const Entity root = instantiate(d, registry, merged);
    CHECK(d.registry().all_of<Static>(root));
}

TEST_CASE("Prefab: the PrefabInstance source is set and removed in the text") {
    TypeRegistry registry;
    registerBuiltinComponents(registry);
    World a;
    const std::string text = savePrefabToString(a, registry, buildCrate(a, 1.0f));
    std::string error;
    const std::string with = setPrefabInstanceSource(text, "project://assets/crate.prefab", &error);
    REQUIRE_MESSAGE(!with.empty(), error);

    World b;
    const Entity root = instantiate(b, registry, with);
    REQUIRE(b.registry().all_of<PrefabInstance>(root));
    CHECK(b.registry().get<PrefabInstance>(root).source == "project://assets/crate.prefab");
    CHECK(countPrefabOverrides(text, with) == 0); // PrefabInstance itself is never an override

    const std::string without = setPrefabInstanceSource(with, "", &error);
    REQUIRE_MESSAGE(!without.empty(), error);
    CHECK(Json::parse(without)["entities"][0]["components"].contains("PrefabInstance") == false);
}

TEST_CASE("Prefab: text that is not a prefab is refused") {
    std::string error;
    CHECK(mergePrefabOverrides("nope", "{}", "{}", &error).empty());
    CHECK_FALSE(error.empty());
    CHECK(setPrefabInstanceSource("{\"entities\": 3}", "x", &error).empty());
    CHECK(countPrefabOverrides("nope", "nope") == -1);
}
