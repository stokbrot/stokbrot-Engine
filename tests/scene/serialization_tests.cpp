// Task 4.5a: scene files.
#include "fps_game/components.hpp"
#include "stok/scene/components.hpp"
#include "stok/scene/reflection.hpp"
#include "stok/scene/serialization.hpp"
#include "stok/scene/transform.hpp"

#include <doctest/doctest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>
#include <string>

using namespace stok;
namespace fs = std::filesystem;

namespace {

struct Link {
    Entity target = entt::null;
    Guid asset;
    int32_t order = 0;
};

struct Health {
    float current = 100.0f;
    float max = 100.0f;
};

void fillRegistry(TypeRegistry &registry, bool withHealth) {
    registerBuiltinComponents(registry);
    registry.registerComponent<Link>("test.Link")
        .field("target", &Link::target)
        .field("asset", &Link::asset)
        .field("order", &Link::order).range(-5, 50);
    if (withHealth) {
        registry.registerComponent<Health>("game.Health").field("current", &Health::current).range(0, 1000).field("max", &Health::max).range(1, 1000);
    }
}

Entity addEntity(World &world, const char *name, const glm::vec3 &position, Entity parent = entt::null) {
    const Entity e = world.create();
    world.registry().emplace<Name>(e, Name{name});
    world.registry().emplace<Transform>(e, Transform{.position = position});
    if (parent != entt::null) {
        REQUIRE(setParent(world, e, parent));
    }
    return e;
}

// A scene with a hierarchy, every kind of field and an entity reference.
void buildScene(World &world) {
    const Entity root = addEntity(world, "root", {1, 2, 3});
    world.registry().get<Transform>(root).rotation = glm::angleAxis(0.5f, glm::normalize(glm::vec3(1, 1, 0)));
    world.registry().get<Transform>(root).scale = {1, 2, 0.1f};
    const Entity a = addEntity(world, "a", {0.1f, 0, 0}, root);
    const Entity b = addEntity(world, "b", {0, 0.2f, 0}, root);
    const Entity c = addEntity(world, "c", {0, 0, 0.3f}, root);
    addEntity(world, "a1", {5, 5, 5}, a);
    world.registry().emplace<MeshRenderer>(b, MeshRenderer{.model = Guid::generate(), .castsShadow = false, .hiddenFromOwner = true});
    world.registry().emplace<LightComponent>(c, LightComponent{.kind = LightKind::Spot, .color = {1, 0.5f, 0.25f}, .intensity = 2.5f});
    world.registry().emplace<CameraComponent>(a, CameraComponent{.fovY = 1.2f});
    world.registry().emplace<Static>(c);
    world.registry().emplace<Link>(a, Link{.target = c, .asset = Guid::generate(), .order = 7});
    world.registry().emplace<Link>(b, Link{});
    addEntity(world, "loose", {-1, -1, -1});
}

Entity findByName(World &world, const std::string &name) {
    for (auto [e, n] : world.registry().view<Name>().each()) {
        if (n.value == name) {
            return e;
        }
    }
    return entt::null;
}

struct TempFile {
    fs::path path;
    explicit TempFile(const char *name) : path(fs::temp_directory_path() / ("stok_scene_test_" + std::string(name))) {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
    ~TempFile() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

const char *VALID = R"({"format":"stok.scene","version":1,"entities":[
 {"id":"00000000000000000000000000000001","components":{"Name":{"value":"one"}}},
 {"id":"00000000000000000000000000000002","parent":"00000000000000000000000000000001","index":0,"components":{"Transform":{"position":[1,2,3]}}}]})";

// loads `text` and expects a failure whose message contains every piece; the world must stay empty
void expectFailure(const TypeRegistry &registry, const std::string &text, std::initializer_list<std::string> pieces) {
    World world;
    std::string error;
    CHECK_FALSE(loadSceneFromString(world, registry, text, "broken.scene", {}, nullptr, &error));
    for (const std::string &piece : pieces) {
        CHECK_MESSAGE(error.find(piece) != std::string::npos, "expected '", piece, "' in: ", error);
    }
    CHECK_MESSAGE(world.stats().entities == 0, "a failed load left entities behind: ", error);
}

} // namespace

TEST_CASE("Scene file: save, load into a new world and save again gives the same bytes and the same scene") {
    TypeRegistry registry;
    fillRegistry(registry, false);
    World original;
    buildScene(original);
    const std::string first = saveSceneToString(original, registry);
    CHECK(saveSceneToString(original, registry) == first); // saving twice

    World loaded;
    SceneLoadResult result;
    std::string error;
    REQUIRE_MESSAGE(loadSceneFromString(loaded, registry, first, "test", {}, &result, &error), error);
    CHECK(result.entities.size() == 6);
    CHECK(result.roots.size() == 2); // root and loose
    CHECK(loaded.stats().entities == 6);
    CHECK(saveSceneToString(loaded, registry) == first); // load then save

    // structural equality, field by field
    const Entity root = findByName(loaded, "root"), a = findByName(loaded, "a"), b = findByName(loaded, "b"), c = findByName(loaded, "c");
    const Entity a1 = findByName(loaded, "a1");
    REQUIRE(root != entt::null);
    CHECK(childrenOf(loaded, root) == std::vector<Entity>{c, b, a}); // the order of the children is kept
    CHECK(childrenOf(original, findByName(original, "root")).size() == 3);
    CHECK(parentOf(loaded, a1) == a);
    const Transform &t = loaded.registry().get<Transform>(root);
    const Transform &t0 = original.registry().get<Transform>(findByName(original, "root"));
    CHECK(t == t0); // float for float, quaternion included
    CHECK(loaded.registry().get<MeshRenderer>(b).model == original.registry().get<MeshRenderer>(findByName(original, "b")).model);
    CHECK_FALSE(loaded.registry().get<MeshRenderer>(b).castsShadow);
    CHECK(loaded.registry().get<MeshRenderer>(b).hiddenFromOwner);
    CHECK(loaded.registry().get<LightComponent>(c).kind == LightKind::Spot);
    CHECK(loaded.registry().get<LightComponent>(c).color == glm::vec3(1, 0.5f, 0.25f));
    CHECK(loaded.registry().get<CameraComponent>(a).fovY == 1.2f);
    CHECK(loaded.registry().all_of<Static>(c));
    const Link &link = loaded.registry().get<Link>(a);
    CHECK(link.target == c); // the reference follows the entity, not the number
    CHECK(link.order == 7);
    CHECK(link.asset == original.registry().get<Link>(findByName(original, "a")).asset);
    CHECK(loaded.registry().get<Link>(b).target == entt::null);
    CHECK(loaded.registry().get<IdComponent>(root).guid == original.registry().get<IdComponent>(findByName(original, "root")).guid);

    // the transform systems work on the loaded scene
    updateTransforms(loaded);
    CHECK(glm::length(glm::vec3(loaded.registry().get<WorldTransform>(root).world[3]) - glm::vec3(1, 2, 3)) < 1e-5f);
}

TEST_CASE("Scene file: the text is sorted, complete and uses short numbers") {
    TypeRegistry registry;
    fillRegistry(registry, false);
    World world;
    const Entity e = addEntity(world, "x", {0.1f, 0.25f, 3.0f});
    const std::string text = saveSceneToString(world, registry);
    CHECK(text.find("\"format\": \"stok.scene\"") != std::string::npos);
    CHECK(text.find("\"version\": 1") != std::string::npos);
    CHECK(text.find("0.1") != std::string::npos);
    CHECK(text.find("0.10000000149") == std::string::npos); // not the widened float
    CHECK(text.find("\"scale\"") != std::string::npos);      // every field is written, even the defaults
    CHECK(text.back() == '\n');
    CHECK(world.registry().all_of<IdComponent>(e)); // saving gave the entity an id

    // two entities come out sorted by id whatever the creation order
    World two;
    const Entity first = two.create(), second = two.create();
    two.registry().emplace<IdComponent>(first, IdComponent{*Guid::parse(std::string(30, 'f') + "00")});
    two.registry().emplace<IdComponent>(second, IdComponent{*Guid::parse("00000000000000000000000000000001")});
    const std::string sorted = saveSceneToString(two, registry);
    CHECK(sorted.find("0000000000000000000000000000001") < sorted.find("ffffffffffffffffffffffffffffff00"));
}

TEST_CASE("Scene file: the lightmap fields of a MeshRenderer are saved and loaded, files without them keep the defaults") {
    TypeRegistry registry;
    fillRegistry(registry, false);
    World world;
    const Entity e = addEntity(world, "lit", {0, 0, 0});
    MeshRenderer renderer;
    renderer.model = Guid::generate();
    renderer.lightmap = 3;
    renderer.lightmapScaleOffset = glm::vec4(0.5f, 0.25f, 0.125f, 0.75f);
    world.registry().emplace<MeshRenderer>(e, renderer);
    const std::string text = saveSceneToString(world, registry);
    CHECK(text.find("\"lightmap\"") != std::string::npos);
    CHECK(text.find("\"lightmapScaleOffset\"") != std::string::npos);

    World loaded;
    SceneLoadResult result;
    std::string error;
    REQUIRE_MESSAGE(loadSceneFromString(loaded, registry, text, "test", {}, &result, &error), error);
    const MeshRenderer &back = loaded.registry().get<MeshRenderer>(result.entities[0]);
    CHECK(back.lightmap == 3);
    CHECK(back.lightmapScaleOffset == glm::vec4(0.5f, 0.25f, 0.125f, 0.75f));
    CHECK(saveSceneToString(loaded, registry) == text);

    // a file written before Task 11.9a has neither field and still loads (version 1), with the defaults
    std::string old = std::regex_replace(text, std::regex(R"(,\s*"lightmap":\s*-?[0-9]+)"), "");
    old = std::regex_replace(old, std::regex(R"(,\s*"lightmapScaleOffset":\s*\[[^\]]*\])"), "");
    REQUIRE(old.find("lightmap") == std::string::npos);
    World legacy;
    REQUIRE_MESSAGE(loadSceneFromString(legacy, registry, old, "legacy", {}, &result, &error), error);
    const MeshRenderer &defaults = legacy.registry().get<MeshRenderer>(result.entities[0]);
    CHECK(defaults.lightmap == -1);
    CHECK(defaults.lightmapScaleOffset == glm::vec4(1.0f, 1.0f, 0.0f, 0.0f));
}

TEST_CASE("Scene file: components this build does not know are kept and written back unchanged") {
    TypeRegistry full, plain;
    fillRegistry(full, true);
    fillRegistry(plain, false);
    World world;
    const Entity e = addEntity(world, "hero", {0, 0, 0});
    world.registry().emplace<Health>(e, Health{.current = 42.5f, .max = 150.0f});
    const std::string original = saveSceneToString(world, full);
    REQUIRE(original.find("game.Health") != std::string::npos);

    World copy;
    SceneLoadResult result;
    std::string error;
    REQUIRE_MESSAGE(loadSceneFromString(copy, plain, original, "plain", {}, &result, &error), error);
    CHECK(result.unknownComponents == 1);
    REQUIRE(copy.registry().all_of<UnknownComponents>(result.entities[0]));
    CHECK(saveSceneToString(copy, plain) == original); // byte for byte

    // and a registry that does know it reads the values back
    World again;
    REQUIRE_MESSAGE(loadSceneFromString(again, full, saveSceneToString(copy, plain), "full", {}, &result, &error), error);
    const Health &health = again.registry().get<Health>(result.entities[0]);
    CHECK(health.current == 42.5f);
    CHECK(health.max == 150.0f);
}

TEST_CASE("Scene file: broken files fail with the file, the entity, the component and the field in the message") {
    TypeRegistry registry;
    fillRegistry(registry, false);
    const std::string one = "00000000000000000000000000000001";
    auto scene = [&](const std::string &entities) { return std::string(R"({"format":"stok.scene","version":1,"entities":[)") + entities + "]}"; };

    expectFailure(registry, "{not json", {"broken.scene", "not valid JSON"});
    expectFailure(registry, R"({"format":"other","version":1,"entities":[]})", {"broken.scene", "not a scene file"});
    expectFailure(registry, R"({"format":"stok.scene","version":2,"entities":[]})", {"broken.scene", "unsupported scene version 2"});
    expectFailure(registry, R"({"format":"stok.scene","entities":[]})", {"(missing)"});
    expectFailure(registry, R"({"format":"stok.scene","version":1})", {"\"entities\" must be an array"});
    expectFailure(registry, scene(R"({"components":{}})"), {"entity #0", "missing \"id\""});
    expectFailure(registry, scene(R"({"id":"nothex"})"), {"entity #0", "32 hex digits"});
    expectFailure(registry, scene(R"({"id":")" + one + R"("},{"id":")" + one + R"("})"), {one, "twice"});
    expectFailure(registry, scene(R"({"id":")" + one + R"(","parent":"00000000000000000000000000000009"})"), {one, "parent", "not in the file"});
    expectFailure(registry, scene(R"({"id":")" + one + R"(","components":{"Transform":{"position":"here"}}})"),
                  {"broken.scene", one, "component 'Transform'", "field 'position'", "array of 3 numbers"});
    expectFailure(registry, scene(R"({"id":")" + one + R"(","components":{"Transform":{"colour":1}}})"), {one, "component 'Transform'", "no field 'colour'"});
    expectFailure(registry, scene(R"({"id":")" + one + R"(","components":{"Light":{"kind":"Laser"}}})"),
                  {one, "component 'Light'", "field 'kind'", "'Laser' is not one of: Directional, Point, Spot"});
    expectFailure(registry, scene(R"({"id":")" + one + R"(","components":{"test.Link":{"order":99}}})"),
                  {one, "component 'test.Link'", "field 'order'", "outside the range"});
    expectFailure(registry, scene(R"({"id":")" + one + R"(","components":{"test.Link":{"target":"00000000000000000000000000000009"}}})"),
                  {one, "component 'test.Link'", "field 'target'", "not in the file"});
    expectFailure(registry, scene(R"({"id":")" + one + R"(","components":{"Id":{}}})"), {one, "component 'Id'"});
    const std::string two = "00000000000000000000000000000002";
    expectFailure(registry, scene(R"({"id":")" + one + R"(","parent":")" + two + R"("},{"id":")" + two + R"(","parent":")" + one + R"("})"), {"cycle"});

    World world;
    std::string error;
    CHECK(loadSceneFromString(world, registry, VALID, "valid.scene", {}, nullptr, &error));
    CHECK_FALSE(loadSceneFromFile(world, registry, fs::temp_directory_path() / "stok_scene_missing.scene", {}, nullptr, &error));
    CHECK(error.find("stok_scene_missing.scene") != std::string::npos);
}

TEST_CASE("Scene file: files are written atomically and read back") {
    TypeRegistry registry;
    fillRegistry(registry, false);
    TempFile file("roundtrip/main.scene");
    World world;
    buildScene(world);
    std::string error;
    REQUIRE_MESSAGE(saveSceneToFile(world, registry, file.path, &error), error);
    CHECK(fs::exists(file.path));
    CHECK_FALSE(fs::exists(file.path.string() + ".tmp"));

    World loaded;
    SceneLoadResult result;
    REQUIRE_MESSAGE(loadSceneFromFile(loaded, registry, file.path, {}, &result, &error), error);
    CHECK(result.entities.size() == 6);
    CHECK(saveSceneToString(loaded, registry) == saveSceneToString(world, registry));
    const SceneStats stats = sceneSerializationStats();
    CHECK(stats.saves >= 3);
    CHECK(stats.loads >= 1);
}

TEST_CASE("Scene file: fresh ids, a parent for the loaded roots, and leaving entities out when saving") {
    TypeRegistry registry;
    fillRegistry(registry, false);
    World source;
    buildScene(source);
    const std::string text = saveSceneToString(source, registry);

    World world;
    const Entity holder = addEntity(world, "holder", {0, 0, 0});
    SceneLoadResult first, second;
    std::string error;
    REQUIRE_MESSAGE(loadSceneFromString(world, registry, text, "copy1", {.freshIds = true, .parent = holder}, &first, &error), error);
    REQUIRE_MESSAGE(loadSceneFromString(world, registry, text, "copy2", {.freshIds = true, .parent = holder}, &second, &error), error);
    CHECK(world.stats().entities == 13);
    CHECK(childrenOf(world, holder).size() == 4); // two roots of each copy
    for (const Entity r : first.roots) {
        CHECK(parentOf(world, r) == holder);
    }
    // the reference of the first copy points inside the first copy
    for (const Entity e : first.entities) {
        if (const Link *l = world.registry().try_get<Link>(e); l && l->target != entt::null) {
            bool inFirst = false;
            for (const Entity f : first.entities) {
                inFirst = inFirst || f == l->target;
            }
            CHECK(inFirst);
        }
    }
    CHECK(world.registry().get<IdComponent>(first.roots[0]).guid != world.registry().get<IdComponent>(second.roots[0]).guid);

    // include filter: leaving out "a" also leaves out its child "a1"
    const std::string filtered = saveSceneToString(source, registry, [](const World &w, Entity e) {
        const Name *n = w.registry().try_get<Name>(e);
        return !(n && n->value == "a");
    });
    World partial;
    SceneLoadResult result;
    REQUIRE_MESSAGE(loadSceneFromString(partial, registry, filtered, "filtered", {}, &result, &error), error);
    CHECK(result.entities.size() == 4);
    CHECK(findByName(partial, "a") == entt::null);
    CHECK(findByName(partial, "a1") == entt::null);
    CHECK(childrenOf(partial, findByName(partial, "root")).size() == 2);
}

TEST_CASE("Prefab: saves one subtree, instantiates it with new ids and remapped references, refuses files without exactly one root") {
    TypeRegistry registry;
    fillRegistry(registry, false);
    World source;
    buildScene(source);
    const Entity root = findByName(source, "root");
    const std::string text = savePrefabToString(source, registry, root);

    // a subtree of a deeper entity is saved without its parent
    const std::string subtree = savePrefabToString(source, registry, findByName(source, "a"));
    World partial;
    SceneLoadResult partialResult;
    std::string error;
    REQUIRE_MESSAGE(loadSceneFromString(partial, registry, subtree, "subtree", {}, &partialResult, &error), error);
    CHECK(partialResult.entities.size() == 2);
    CHECK(partialResult.roots.size() == 1);
    CHECK(partial.registry().get<Link>(findByName(partial, "a")).target == entt::null); // it pointed at "c", outside the subtree

    World world;
    const Entity holder = addEntity(world, "holder", {0, 0, 0});
    Entity first = entt::null, second = entt::null;
    REQUIRE_MESSAGE(instantiatePrefabFromString(world, registry, text, "p1", holder, &first, &error), error);
    REQUIRE_MESSAGE(instantiatePrefabFromString(world, registry, text, "p2", holder, &second, &error), error);
    CHECK(world.stats().entities == 1 + 5 + 5); // the loose entity is not part of the prefab
    CHECK(parentOf(world, first) == holder);
    CHECK(parentOf(world, second) == holder);
    CHECK(world.registry().get<IdComponent>(first).guid != world.registry().get<IdComponent>(second).guid);
    CHECK(world.registry().get<IdComponent>(first).guid != source.registry().get<IdComponent>(root).guid);

    // the three children keep their order (the same names in the same positions as in the source), and the reference inside the first
    // instance points into the first instance
    const std::vector<Entity> children = childrenOf(world, first);
    const std::vector<Entity> original = childrenOf(source, root);
    REQUIRE(children.size() == 3);
    for (size_t i = 0; i < 3; ++i) {
        REQUIRE(world.registry().get<Name>(children[i]).value == source.registry().get<Name>(original[i]).value);
    }
    Entity a = entt::null, c = entt::null;
    for (const Entity child : children) {
        const std::string &childName = world.registry().get<Name>(child).value;
        a = childName == "a" ? child : a;
        c = childName == "c" ? child : c;
    }
    CHECK(world.registry().get<Link>(a).target == c);

    // saving an instance gives the same structure as the original prefab text (ids differ, so compare through another instantiation)
    World again;
    Entity copy = entt::null;
    REQUIRE_MESSAGE(instantiatePrefabFromString(again, registry, savePrefabToString(world, registry, first), "again", entt::null, &copy, &error), error);
    CHECK(again.stats().entities == 5);
    CHECK(world.registry().get<Transform>(first) == again.registry().get<Transform>(copy));

    // two roots (a whole scene) are refused and nothing stays behind
    World refused;
    CHECK_FALSE(instantiatePrefabFromString(refused, registry, saveSceneToString(source, registry), "two.prefab", entt::null, nullptr, &error));
    CHECK(error.find("exactly one root") != std::string::npos);
    CHECK(error.find("two.prefab") != std::string::npos);
    CHECK(refused.stats().entities == 0);
}

// Not a test by itself: tests/scene_roundtrip.py runs it with STOK_E2E_SCENE_OUT set to build a scene in code and save it, then loads that
// file in a new player process (Task 4.5b). Without the variable the case does nothing.
TEST_CASE("Scene e2e writer without an output path does nothing") {
    char *out = nullptr;
    size_t outLength = 0;
    if (_dupenv_s(&out, &outLength, "STOK_E2E_SCENE_OUT") != 0 || !out) {
        return;
    }
    const std::string outPath = out;
    free(out);
    TypeRegistry registry;
    registerBuiltinComponents(registry);
    fps_game::registerComponents(registry); // the plain player does not have it: its re-save must keep the component (Task 4.7)
    World world;
    const Entity crate = addEntity(world, "Crate", {0, 0.5f, 0});
    world.registry().emplace<fps_game::Health>(crate, fps_game::Health{80.0f, 120.0f});
    world.registry().get<Transform>(crate).rotation = glm::angleAxis(0.6f, glm::vec3(0, 1, 0));
    world.registry().emplace<MeshRenderer>(crate, MeshRenderer{.model = *Guid::parse("d2982df29d5c995911d5a139b3ef07d3")});
    const Entity child = addEntity(world, "Small crate", {1.5f, 0, 0}, crate);
    world.registry().get<Transform>(child).scale = glm::vec3(0.5f);
    world.registry().emplace<MeshRenderer>(child, MeshRenderer{.model = *Guid::parse("d2982df29d5c995911d5a139b3ef07d3")});
    const Entity camera = addEntity(world, "Camera", {2, 2, 4});
    world.registry().get<Transform>(camera).rotation = glm::angleAxis(-0.4f, glm::vec3(1, 0, 0)) * glm::angleAxis(0.4f, glm::vec3(0, 1, 0));
    world.registry().emplace<CameraComponent>(camera, CameraComponent{.active = true});
    const Entity sun = addEntity(world, "Sun", {0, 5, 0});
    world.registry().emplace<LightComponent>(sun, LightComponent{.kind = LightKind::Directional, .intensity = 3.0f});
    std::string error;
    REQUIRE_MESSAGE(saveSceneToFile(world, registry, outPath, &error), error);
}
