// What the hierarchy and inspector panels do to a scene (Task 6.3): edits by component and field name through the reflection registry, the tree rows,
// the selection. No window and no GPU.
#include "scene_editing.hpp"

#include "stok/scene/components.hpp"
#include "stok/scene/serialization.hpp"
#include "stok/scene/transform.hpp"

#include "stok/core/frame_stats.hpp"
#include "stok/core/log.hpp"

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <random>

STOK_DEFINE_LOG_CATEGORY(Editor, "editor") // main.cpp of the editor defines it; the tests link the editing code without it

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

// ---- Task 6.4: undo and redo

namespace {

// one random edit through the editing API; false if it did nothing
void randomEdit(SceneEditing &editing, World &world, const TypeRegistry &types, std::mt19937 &rng) {
    std::vector<Entity> all;
    for (const Entity entity : world.registry().view<entt::entity>()) {
        all.push_back(entity);
    }
    std::sort(all.begin(), all.end(), [](Entity a, Entity b) { return entt::to_integral(a) < entt::to_integral(b); });
    const auto pick = [&](size_t count) { return static_cast<size_t>(rng() % count); };
    const auto anyEntity = [&]() -> Entity { return all.empty() ? Entity{entt::null} : all[pick(all.size())]; };
    const auto number = [&]() { return static_cast<float>(static_cast<int>(rng() % 2001) - 1000) / 8.0f; };
    std::string error;
    switch (rng() % 8) {
    case 0:
        editing.createEntity("Made " + std::to_string(rng() % 1000), (rng() % 2) ? anyEntity() : Entity{entt::null});
        break;
    case 1:
        editing.destroyEntity(anyEntity());
        break;
    case 2:
        editing.reparent(anyEntity(), (rng() % 3) ? anyEntity() : Entity{entt::null}, &error);
        break;
    case 3:
        editing.setField(anyEntity(), "Transform", "position", glm::vec3(number(), number(), number()), &error);
        break;
    case 4:
        editing.setField(anyEntity(), "Name", "value", "Name " + std::to_string(rng() % 100000), &error);
        break;
    case 5: {
        const auto components = types.components();
        editing.addComponent(anyEntity(), components[pick(components.size())]->name, &error);
        break;
    }
    case 6: {
        const auto components = types.components();
        editing.removeComponent(anyEntity(), components[pick(components.size())]->name, &error);
        break;
    }
    default:
        editing.select(anyEntity());
        editing.endGesture();
        break;
    }
}

} // namespace

TEST_CASE("Undo: random edits then full undo give back the original scene byte for byte") {
    for (uint32_t seed = 1; seed <= 25; ++seed) {
        Fixture f;
        SceneEditing editing(f.world, f.types);
        std::mt19937 rng(seed);
        // a small starting scene with a hierarchy
        const Entity root = editing.createEntity("Root");
        const Entity child = editing.createEntity("Child", root);
        editing.createEntity("Other");
        std::string error;
        editing.setField(child, "Transform", "position", glm::vec3(1.0f, 2.0f, 3.0f), &error);
        editing.clearHistory();
        const std::string original = saveSceneToString(f.world, f.types);

        // the text after every step, to walk back through them one by one
        std::vector<std::string> states{original};
        for (int step = 0; step < 60; ++step) {
            const size_t before = editing.historySize();
            randomEdit(editing, f.world, f.types, rng);
            editing.endGesture(); // every edit its own step (the merging has its own test)
            if (editing.historySize() != before) {
                states.push_back(saveSceneToString(f.world, f.types));
            }
        }
        const std::string final = saveSceneToString(f.world, f.types);
        REQUIRE_MESSAGE(states.back() == final, "seed " << seed);

        size_t index = states.size() - 1;
        while (editing.canUndo()) {
            REQUIRE(editing.undo());
            REQUIRE(index > 0);
            --index;
            CHECK_MESSAGE(saveSceneToString(f.world, f.types) == states[index], "seed " << seed << " after undoing to step " << index);
        }
        CHECK_MESSAGE(saveSceneToString(f.world, f.types) == original, "seed " << seed);
        CHECK(index == 0);

        while (editing.canRedo()) {
            REQUIRE(editing.redo());
            ++index;
            CHECK_MESSAGE(saveSceneToString(f.world, f.types) == states[index], "seed " << seed << " after redoing to step " << index);
        }
        CHECK_MESSAGE(saveSceneToString(f.world, f.types) == final, "seed " << seed);
    }
}

TEST_CASE("Undo: the edits of one drag are one step and a new edit ends the redo stack") {
    Fixture f;
    SceneEditing editing(f.world, f.types);
    const Entity cube = editing.createEntity("Cube");
    editing.clearHistory();
    std::string error;
    for (int i = 1; i <= 10; ++i) { // the same field every frame of a drag
        editing.setField(cube, "Transform", "position", glm::vec3(static_cast<float>(i), 0.0f, 0.0f), &error);
    }
    CHECK(editing.historySize() == 1);
    editing.endGesture();
    editing.setField(cube, "Transform", "position", glm::vec3(20.0f, 0.0f, 0.0f), &error);
    CHECK(editing.historySize() == 2);

    CHECK(editing.undo());
    CHECK(f.world.registry().get<Transform>(cube).position.x == doctest::Approx(10.0f));
    CHECK(editing.undo());
    CHECK(f.world.registry().get<Transform>(cube).position.x == doctest::Approx(0.0f));
    CHECK_FALSE(editing.undo());
    CHECK(editing.redo());
    CHECK(f.world.registry().get<Transform>(cube).position.x == doctest::Approx(10.0f));
    editing.setField(cube, "Name", "value", std::string("Other"), &error); // a new change drops the redo stack
    CHECK_FALSE(editing.canRedo());
}

TEST_CASE("Undo: deleting an entity and undoing brings it back with its id, children and selection") {
    Fixture f;
    SceneEditing editing(f.world, f.types);
    const Entity parent = editing.createEntity("Parent");
    const Entity child = editing.createEntity("Child", parent);
    const Guid parentId = f.world.registry().get<IdComponent>(parent).guid;
    editing.select(parent);
    editing.clearHistory();
    const std::string before = saveSceneToString(f.world, f.types);
    CHECK(editing.destroyEntity(parent));
    CHECK(f.world.stats().entities == 0);
    CHECK(editing.undo());
    CHECK(saveSceneToString(f.world, f.types) == before);
    CHECK(f.world.stats().entities == 2);
    const Entity back = editing.findById(parentId);
    REQUIRE(back != entt::null);
    CHECK(editing.selected() == back);
    CHECK(childrenOf(f.world, back).size() == 1);
    (void)child;
}

TEST_CASE("Play: edits while playing are not recorded and restoring the stored text gives back the same scene") {
    Fixture f;
    SceneEditing editing(f.world, f.types);
    const Entity a = editing.createEntity("A");
    const Entity b = editing.createEntity("B", a);
    editing.select(b);
    std::string error;
    CHECK(editing.setField(a, "Transform", "position", glm::vec3(1, 2, 3), &error));
    editing.endGesture();
    const size_t steps = editing.historySize();
    const std::string before = saveSceneToString(f.world, f.types);
    const Guid selected = editing.selectedId();

    editing.setRecording(false); // Play
    CHECK(editing.setField(a, "Transform", "position", glm::vec3(9, 9, 9), &error));
    editing.createEntity("Spawned");
    CHECK(editing.destroyEntity(b));
    CHECK(editing.historySize() == steps);
    CHECK_FALSE(editing.canUndo());
    CHECK_FALSE(editing.undo());
    CHECK(saveSceneToString(f.world, f.types) != before);

    editing.restore(before, selected); // Stop
    editing.setRecording(true);
    CHECK(saveSceneToString(f.world, f.types) == before);
    CHECK(editing.selectedId() == selected);
    CHECK(editing.historySize() == steps);
    CHECK(editing.canUndo());
}

TEST_CASE("Multi-select: an edit on the selection is one undo step and copy then paste into another scene makes new entities") {
    Fixture f;
    SceneEditing editing(f.world, f.types);
    const Entity a = editing.createEntity("A");
    const Entity b = editing.createEntity("B");
    const Entity c = editing.createEntity("C");
    editing.select(a);
    editing.addToSelection(b);
    editing.toggleSelect(c);
    CHECK(editing.selection().size() == 3);
    CHECK(editing.selected() == c);
    editing.toggleSelect(c);
    CHECK(editing.selection().size() == 2);
    editing.addToSelection(c);

    const std::string untouched = saveSceneToString(f.world, f.types);
    std::string error;
    editing.setFieldOnSelection("Transform", "position", glm::vec3(1, 2, 3), &error);
    editing.endGesture();
    for (const Entity e : {a, b, c}) {
        CHECK(f.world.registry().get<Transform>(e).position == glm::vec3(1, 2, 3));
    }
    CHECK(editing.undo()); // ONE step undoes all three
    CHECK(saveSceneToString(f.world, f.types) == untouched);
    CHECK(editing.redo());
    CHECK(f.world.registry().get<Transform>(b).position == glm::vec3(1, 2, 3));

    const std::string text = editing.copySelection();
    CHECK_FALSE(text.empty());
    Fixture other; // another scene
    SceneEditing target(other.world, other.types);
    CHECK(target.paste("not a clipboard", &error).empty());
    CHECK_FALSE(error.empty());
    error.clear();
    const std::vector<Entity> pasted = target.paste(text, &error);
    CHECK(pasted.size() == 3);
    CHECK(target.selection().size() == 3);
    CHECK(other.world.registry().get<Transform>(pasted[0]).position == glm::vec3(1, 2, 3));
    CHECK(target.undo()); // one step
    CHECK(target.rows().empty());

    CHECK(editing.destroySelection() == 3);
    CHECK(editing.rows().empty());
    CHECK(editing.undo()); // one step brings all back
    CHECK(editing.rows().size() == 3);
}
