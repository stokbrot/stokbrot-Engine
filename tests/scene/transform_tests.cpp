// Task 4.2: transforms, hierarchy and the dirty-driven update.
#include "stok/scene/transform.hpp"

#include <doctest/doctest.h>

#include <chrono>
#include <cstdio>
#include <vector>

using namespace stok;

namespace {

Entity makeEntity(World &world, const glm::vec3 &position, Entity parent = entt::null) {
    const Entity e = world.create();
    world.registry().emplace<Transform>(e, Transform{.position = position});
    if (parent != entt::null) {
        REQUIRE(setParent(world, e, parent));
    }
    return e;
}

glm::vec3 worldPosition(const World &world, Entity e) {
    return glm::vec3(world.registry().get<WorldTransform>(e).world[3]);
}

bool near(const glm::vec3 &a, const glm::vec3 &b) {
    return glm::length(a - b) < 1e-4f;
}

} // namespace

TEST_CASE("Transform: nested transforms compose parent * child") {
    World world;
    const Entity root = world.create();
    world.registry().emplace<Transform>(root, Transform{.position = {10, 0, 0},
                                                         .rotation = glm::angleAxis(glm::radians(90.0f), glm::vec3(0, 1, 0)),
                                                         .scale = {2, 2, 2}});
    const Entity child = makeEntity(world, {1, 0, 0}, root);
    const Entity grandchild = makeEntity(world, {0, 0, 1}, child);
    CHECK(updateTransforms(world) == 3);
    // child local (1,0,0): scaled 2 -> (2,0,0), rotated +90 deg about Y -> (0,0,-2), moved by (10,0,0)
    CHECK(near(worldPosition(world, child), {10, 0, -2}));
    // grandchild local (0,0,1) in the child's frame (scale 2, rotated): (0,0,1)*2 -> rotated -> (2,0,0), plus the child position
    CHECK(near(worldPosition(world, grandchild), {12, 0, -2}));
    CHECK(near(glm::vec3(world.registry().get<WorldTransform>(grandchild).world[0]), {0, 0, -2})); // the x axis, scaled 2 and rotated
}

TEST_CASE("Transform: moving a parent updates exactly its subtree, an unchanged frame updates nothing") {
    World world;
    const Entity a = makeEntity(world, {1, 0, 0});
    const Entity a1 = makeEntity(world, {0, 1, 0}, a);
    const Entity a2 = makeEntity(world, {0, 2, 0}, a);
    const Entity a11 = makeEntity(world, {0, 0, 1}, a1);
    const Entity b = makeEntity(world, {-5, 0, 0});
    const Entity b1 = makeEntity(world, {0, 3, 0}, b);
    CHECK(updateTransforms(world) == 6);
    CHECK(updateTransforms(world) == 0);

    world.registry().get<Transform>(a).position = {2, 0, 0};
    CHECK(updateTransforms(world) == 4); // a, a1, a2, a11 and nothing of b
    CHECK(near(worldPosition(world, a11), {2, 1, 1}));
    CHECK(near(worldPosition(world, b1), {-5, 3, 0}));
    CHECK(updateTransforms(world) == 0);

    world.registry().get<Transform>(a1).position = {0, 5, 0};
    CHECK(updateTransforms(world) == 2); // a1 and a11, not its parent and not its sibling a2
    CHECK(near(worldPosition(world, a11), {2, 5, 1}));
    CHECK(near(worldPosition(world, a2), {2, 2, 0}));

    // a parent and a descendant changed in the same frame: each is recomputed once
    world.registry().get<Transform>(a).position = {0, 0, 0};
    world.registry().get<Transform>(a11).position = {0, 0, 7};
    CHECK(updateTransforms(world) == 4);
    CHECK(near(worldPosition(world, a11), {0, 5, 7}));
    CHECK(world.stats().transformsUpdated == 6 + 4 + 2 + 4);
}

TEST_CASE("Transform: static entities are not watched but follow their parent") {
    World world;
    const Entity parent = makeEntity(world, {0, 0, 0});
    const Entity stat = makeEntity(world, {1, 0, 0}, parent);
    world.registry().emplace<Static>(stat);
    CHECK(updateTransforms(world) == 2);

    world.registry().get<Transform>(stat).position = {9, 9, 9}; // ignored: static
    CHECK(updateTransforms(world) == 0);
    CHECK(near(worldPosition(world, stat), {1, 0, 0}));

    world.registry().get<Transform>(parent).position = {0, 4, 0};
    CHECK(updateTransforms(world) == 2);
    CHECK(near(worldPosition(world, stat), {9, 13, 9})); // picks up its changed local transform when its parent moves
}

TEST_CASE("Transform: re-parenting without and with keepWorld") {
    World world;
    const Entity p1 = makeEntity(world, {10, 0, 0});
    const Entity p2 = world.create();
    world.registry().emplace<Transform>(p2, Transform{.position = {0, 0, 0}, .scale = {2, 2, 2}});
    const Entity child = makeEntity(world, {1, 1, 1}, p1);
    updateTransforms(world);
    REQUIRE(near(worldPosition(world, child), {11, 1, 1}));

    REQUIRE(setParent(world, child, p2, false));
    updateTransforms(world);
    CHECK(near(world.registry().get<Transform>(child).position, {1, 1, 1})); // local kept
    CHECK(near(worldPosition(world, child), {2, 2, 2}));                     // world changed
    CHECK(parentOf(world, child) == p2);
    CHECK(childrenOf(world, p1).empty());

    REQUIRE(setParent(world, child, p1, true));
    CHECK(near(worldPosition(world, child), {2, 2, 2}));                       // world kept
    CHECK(near(world.registry().get<Transform>(child).position, {-8, 2, 2})); // local changed
    updateTransforms(world);
    CHECK(near(worldPosition(world, child), {2, 2, 2}));

    REQUIRE(setParent(world, child, entt::null, true)); // to a root, world kept
    CHECK(near(world.registry().get<Transform>(child).position, {2, 2, 2}));
    CHECK(parentOf(world, child) == entt::null);
}

TEST_CASE("Hierarchy: cycles and dead entities are refused, sibling links stay consistent") {
    World world;
    const Entity a = makeEntity(world, {0, 0, 0});
    const Entity b = makeEntity(world, {0, 0, 0}, a);
    const Entity c = makeEntity(world, {0, 0, 0}, b);
    CHECK_FALSE(setParent(world, a, a));
    CHECK_FALSE(setParent(world, a, c));
    CHECK_FALSE(setParent(world, a, b));
    CHECK(parentOf(world, a) == entt::null);
    CHECK(isDescendantOf(world, c, a));
    CHECK_FALSE(isDescendantOf(world, a, c));

    const Entity dead = world.create();
    world.destroy(dead);
    CHECK_FALSE(setParent(world, b, dead));
    CHECK_FALSE(setParent(world, dead, a));

    const Entity s1 = makeEntity(world, {0, 0, 0}, a);
    const Entity s2 = makeEntity(world, {0, 0, 0}, a);
    CHECK(childrenOf(world, a) == std::vector<Entity>{s2, s1, b}); // newest first
    setParent(world, s1, entt::null);                              // remove from the middle/end
    CHECK(childrenOf(world, a) == std::vector<Entity>{s2, b});
    setParent(world, s2, entt::null);
    CHECK(childrenOf(world, a) == std::vector<Entity>{b});
}

TEST_CASE("Hierarchy: destroying a parent destroys its subtree, destroying a child unlinks it") {
    World world;
    const Entity a = makeEntity(world, {0, 0, 0});
    const Entity b = makeEntity(world, {0, 0, 0}, a);
    const Entity b1 = makeEntity(world, {0, 0, 0}, b);
    const Entity c = makeEntity(world, {0, 0, 0}, a);
    const Entity other = makeEntity(world, {0, 0, 0});
    REQUIRE(world.stats().entities == 5);

    world.destroy(c);
    CHECK(childrenOf(world, a) == std::vector<Entity>{b});
    world.destroy(a);
    CHECK_FALSE(world.valid(a));
    CHECK_FALSE(world.valid(b));
    CHECK_FALSE(world.valid(b1));
    CHECK(world.valid(other));
    CHECK(world.stats().entities == 1);
    CHECK(world.stats().entitiesDestroyed == 4);
}

TEST_CASE("Transform: systems snapshot previous at the tick start and update after the tick") {
    World world;
    registerTransformSystems(world);
    const Entity e = makeEntity(world, {0, 0, 0});
    world.runFixedTick(0.1); // first update: previous = world
    CHECK(near(glm::vec3(world.registry().get<WorldTransform>(e).previous[3]), {0, 0, 0}));

    world.addSystem(Stage::Physics, "move", [e](World &w, const StageContext &) { w.registry().get<Transform>(e).position.x += 1.0f; });
    world.runFixedTick(0.1);
    const WorldTransform &wt = world.registry().get<WorldTransform>(e);
    CHECK(near(glm::vec3(wt.previous[3]), {0, 0, 0}));
    CHECK(near(glm::vec3(wt.world[3]), {1, 0, 0}));
    world.runFixedTick(0.1);
    CHECK(near(glm::vec3(wt.previous[3]), {1, 0, 0}));
    CHECK(near(glm::vec3(wt.world[3]), {2, 0, 0}));

    // a frame-stage move is picked up by the extraction update before anything is drawn
    world.registry().get<Transform>(e).position.y = 5.0f;
    world.runFrame(0.016, 0.5);
    CHECK(near(glm::vec3(wt.world[3]), {2, 5, 0}));
}

TEST_CASE("Transform: interpolation is exact at 0 and 1 and halfway in between") {
    WorldTransform wt;
    wt.previous = toMatrix({.position = {0, 0, 0}, .rotation = glm::angleAxis(0.0f, glm::vec3(0, 1, 0)), .scale = {1, 1, 1}});
    wt.world = toMatrix({.position = {2, 4, 0}, .rotation = glm::angleAxis(glm::radians(90.0f), glm::vec3(0, 1, 0)), .scale = {3, 3, 3}});
    CHECK(interpolateWorld(wt, 0.0f) == wt.previous);
    CHECK(interpolateWorld(wt, 1.0f) == wt.world);
    const Transform half = fromMatrix(interpolateWorld(wt, 0.5f));
    CHECK(near(half.position, {1, 2, 0}));
    CHECK(near(half.scale, {2, 2, 2}));
    CHECK(glm::abs(glm::dot(half.rotation, glm::angleAxis(glm::radians(45.0f), glm::vec3(0, 1, 0)))) > 0.99999f);
    wt.previous = wt.world; // did not move in the tick: no decomposition, the exact matrix
    CHECK(interpolateWorld(wt, 0.3f) == wt.world);
}

TEST_CASE("Transform: fromMatrix undoes toMatrix") {
    const Transform t{.position = {1, -2, 3}, .rotation = glm::angleAxis(0.7f, glm::normalize(glm::vec3(1, 2, 3))), .scale = {2, 0.5f, 3}};
    const Transform back = fromMatrix(toMatrix(t));
    CHECK(near(back.position, t.position));
    CHECK(near(back.scale, t.scale));
    CHECK(glm::abs(glm::dot(back.rotation, t.rotation)) > 0.99999f);
}

TEST_CASE("Transform: 100k entities, full update and a one-subtree update, times reported (slow)" * doctest::test_suite("slow")) {
    World world;
    // 1000 roots, each with a chain of 99 entities below it
    std::vector<Entity> roots;
    for (int r = 0; r < 1000; ++r) {
        const Entity root = makeEntity(world, {float(r), 0, 0});
        roots.push_back(root);
        Entity parent = root;
        for (int i = 0; i < 99; ++i) {
            parent = makeEntity(world, {0, 0.01f, 0}, parent);
        }
    }
    REQUIRE(world.stats().entities == 100000);

    using Clock = std::chrono::steady_clock;
    auto t0 = Clock::now();
    CHECK(updateTransforms(world) == 100000);
    auto t1 = Clock::now();
    CHECK(updateTransforms(world) == 0);
    auto t2 = Clock::now();
    world.registry().get<Transform>(roots[10]).position.y = 1.0f;
    CHECK(updateTransforms(world) == 100);
    auto t3 = Clock::now();
    const auto ms = [](auto a, auto b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
    std::printf("[transform 100k] first update %.2f ms, unchanged frame %.2f ms, one subtree of 100 %.2f ms\n", ms(t0, t1), ms(t1, t2), ms(t2, t3));
}
