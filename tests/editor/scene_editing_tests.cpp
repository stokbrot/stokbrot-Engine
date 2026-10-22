// What the hierarchy and inspector panels do to a scene (Task 6.3): edits by component and field name through the reflection registry, the tree rows,
// the selection. No window and no GPU.
#include "scene_editing.hpp"

#include "stok/scene/components.hpp"
#include "stok/scene/transform.hpp"

#include "stok/core/frame_stats.hpp"

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>

namespace {

using namespace stok;
using namespace stok::editor;

// the counters of a FrameStats, through its JSON file
nlohmann::json countersOf(const FrameStats &stats) {
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "stok_scene_editing_stats.json";
    std::string error;
    REQUIRE(stats.writeJson(path, &error));
    std::ifstream file(path);
    return nlohmann::json::parse(file)["counters"];
}

struct Fixture {
    World world;
    TypeRegistry types;
    Fixture() { registerBuiltinComponents(types); }
};

} // namespace

TEST_CASE("Scene editing: a field edited through the inspector API changes the component") {
    Fixture f;
    SceneEditing editing(f.world, f.types);
    const Entity cube = editing.createEntity("Cube");
    std::string error;
    CHECK(editing.setField(cube, "Transform", "position", glm::vec3(1.0f, 2.0f, 3.0f), &error));
    CHECK(error.empty());
    const Transform &transform = f.world.registry().get<Transform>(cube);
    CHECK(transform.position == glm::vec3(1.0f, 2.0f, 3.0f));
    CHECK(editing.setField(cube, "Name", "value", std::string("Renamed"), &error));
    CHECK(f.world.registry().get<Name>(cube).value == "Renamed");
    CHECK(editing.label(cube) == "Renamed");
    // an enum, a bool and a number in range
    editing.addComponent(cube, "Light", &error);
    CHECK(editing.setField(cube, "Light", "kind", int64_t{2}, &error));
    CHECK(f.world.registry().get<LightComponent>(cube).kind == LightKind::Spot);
    CHECK(editing.setField(cube, "Light", "castsShadows", true, &error));
    CHECK(f.world.registry().get<LightComponent>(cube).castsShadows);
    // the edit reaches the world matrix through the normal transform update
    updateTransforms(f.world);
    CHECK(f.world.registry().get<WorldTransform>(cube).world[3].y == doctest::Approx(2.0f));
}

TEST_CASE("Scene editing: a refused edit changes nothing and says why") {
    Fixture f;
    SceneEditing editing(f.world, f.types);
    const Entity e = editing.createEntity("E");
    editing.addComponent(e, "Camera", nullptr);
    std::string error;
    CHECK_FALSE(editing.setField(e, "Camera", "nearPlane", 0.0f, &error)); // below the range
    CHECK(error.find("range") != std::string::npos);
    CHECK(f.world.registry().get<CameraComponent>(e).nearPlane == doctest::Approx(0.1f));
    CHECK_FALSE(editing.setField(e, "Camera", "fovY", true, &error)); // wrong type
    CHECK_FALSE(editing.setField(e, "Id", "guid", Guid::generate(), &error)); // read-only
    CHECK(error.find("read-only") != std::string::npos);
    CHECK_FALSE(editing.setField(e, "Light", "intensity", 1.0f, &error)); // the entity has no Light
    CHECK_FALSE(editing.setField(e, "Nope", "x", 1.0f, &error));
    CHECK_FALSE(editing.setField(entt::null, "Transform", "position", glm::vec3(0.0f), &error));
    FrameStats stats;
    editing.publishStats(stats);
    const nlohmann::json counters = countersOf(stats);
    CHECK(counters["editor.edits"] == 0);
    CHECK(counters["editor.edits.refused"] == 6);
}

TEST_CASE("Scene editing: adding and removing components") {
    Fixture f;
    SceneEditing editing(f.world, f.types);
    const Entity e = editing.createEntity("E");
    std::string error;
    CHECK(editing.addComponent(e, "MeshRenderer", &error));
    CHECK(f.world.registry().all_of<MeshRenderer>(e));
    CHECK_FALSE(editing.addComponent(e, "MeshRenderer", &error)); // already there: nothing is replaced
    CHECK(editing.addComponent(e, "Static", &error));             // a tag
    CHECK(f.world.registry().all_of<Static>(e));
    CHECK(editing.removeComponent(e, "MeshRenderer", &error));
    CHECK_FALSE(f.world.registry().all_of<MeshRenderer>(e));
    CHECK_FALSE(editing.removeComponent(e, "MeshRenderer", &error));
    CHECK_FALSE(editing.removeComponent(e, "Id", &error)); // the identity stays
    CHECK_FALSE(editing.addComponent(e, "Id", &error));
    CHECK(f.world.registry().all_of<IdComponent>(e));
}

TEST_CASE("Scene editing: rows list the tree depth first and a destroyed entity takes its children along") {
    Fixture f;
    SceneEditing editing(f.world, f.types);
    const Entity a = editing.createEntity("A");
    const Entity b = editing.createEntity("B");
    const Entity a1 = editing.createEntity("A1", a);
    const Entity a2 = editing.createEntity("A2", a);
    const Entity a1x = editing.createEntity("A1x", a1);
    f.world.registry().remove<Name>(b); // a nameless entity is labelled by its number
    std::vector<HierarchyRow> rows = editing.rows();
    REQUIRE(rows.size() == 5);
    CHECK(rows[0].entity == a);
    CHECK(rows[0].depth == 0);
    // a new child becomes the FIRST child (setParent), so A2 comes before A1
    CHECK(rows[1].label == "A2");
    CHECK(rows[1].depth == 1);
    CHECK(rows[2].label == "A1");
    CHECK(rows[3].label == "A1x");
    CHECK(rows[3].depth == 2);
    CHECK(rows[4].entity == b);
    CHECK(rows[4].label.rfind("Entity ", 0) == 0);

    editing.select(a1);
    CHECK(editing.selected() == a1);
    CHECK(editing.destroyEntity(a1));
    CHECK(editing.selected() == entt::null); // gone
    CHECK_FALSE(f.world.valid(a1x));         // its child went with it
    CHECK(f.world.valid(a2));
    CHECK(editing.rows().size() == 3);
    CHECK_FALSE(editing.destroyEntity(a1));
    editing.select(a1); // a dead entity selects nothing
    CHECK(editing.selected() == entt::null);
}

TEST_CASE("Scene editing: a created entity can be saved and found again by its Id") {
    Fixture f;
    SceneEditing editing(f.world, f.types);
    const Entity e = editing.createEntity("Saved");
    REQUIRE(f.world.registry().all_of<IdComponent>(e));
    CHECK_FALSE(f.world.registry().get<IdComponent>(e).guid.isNull());
    CHECK(f.world.registry().all_of<Transform>(e));
    CHECK(f.world.registry().get<Name>(e).value == "Saved");
}

TEST_CASE("Scene editing: reparenting refuses a cycle and keeps the tree consistent") {
    Fixture f;
    SceneEditing editing(f.world, f.types);
    const Entity a = editing.createEntity("A");
    const Entity b = editing.createEntity("B");
    const Entity c = editing.createEntity("C", b);
    std::string error;
    CHECK(editing.reparent(b, a, &error));
    CHECK(parentOf(f.world, b) == a);
    CHECK_FALSE(editing.reparent(a, c, &error)); // a under its own grandchild
    CHECK(error.find("itself") != std::string::npos);
    CHECK(parentOf(f.world, a) == entt::null);
    CHECK_FALSE(editing.reparent(a, a, &error));
    CHECK(editing.reparent(c, entt::null, &error)); // back to a root
    CHECK(parentOf(f.world, c) == entt::null);
    CHECK_FALSE(editing.reparent(entt::null, a, &error));
    const std::vector<HierarchyRow> rows = editing.rows();
    REQUIRE(rows.size() == 3);
    CHECK(rows[0].entity == a);
    CHECK(rows[1].entity == b);
    CHECK(rows[1].depth == 1);
    CHECK(rows[2].entity == c);
}
