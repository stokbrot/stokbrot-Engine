// Entity > Cube / Plane (editor round 2): the generated .glb and .meta, and the entity edits that
// use them. No window and no GPU.
#include "primitives.hpp"
#include "scene_editing.hpp"
#include "stok/scene/components.hpp"

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <cstring>
#include <filesystem>

namespace {

using namespace stok;
using namespace stok::editor;

struct Fixture {
    World world;
    TypeRegistry types;
    Fixture() { registerBuiltinComponents(types); }
};

uint32_t readU32(const std::string &bytes, size_t at) {
    uint32_t v = 0;
    std::memcpy(&v, bytes.data() + at, 4);
    return v;
}

} // namespace

TEST_CASE("Primitives: the generated glb has a valid header and the meta names its guid") {
    for (const PrimitiveKind kind : ALL_PRIMITIVES) {
        const std::string glb = buildPrimitiveGlb(kind);
        REQUIRE(glb.size() > 28);
        CHECK(readU32(glb, 0) == 0x46546C67u); // "glTF"
        CHECK(readU32(glb, 4) == 2u);
        CHECK(readU32(glb, 8) == glb.size());
        const auto meta = nlohmann::json::parse(buildPrimitiveMeta(kind));
        CHECK(meta["importer"] == "model");
        CHECK(meta["guid"].get<std::string>() == primitiveGuid(kind).toString());
    }
    CHECK(primitiveGuid(PrimitiveKind::Cube) != primitiveGuid(PrimitiveKind::Plane));
}

TEST_CASE("Primitives: ensurePrimitiveAssets writes once and leaves existing files alone") {
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / "stok_primitives_test";
    std::filesystem::remove_all(root);
    std::string error;
    bool written = false;
    REQUIRE(ensurePrimitiveAssets(root, PrimitiveKind::Cube, &error, &written));
    CHECK(written);
    CHECK(std::filesystem::exists(root / primitiveSourcePath(PrimitiveKind::Cube)));
    CHECK(std::filesystem::exists(root / (primitiveSourcePath(PrimitiveKind::Cube) + ".meta")));
    REQUIRE(ensurePrimitiveAssets(root, PrimitiveKind::Cube, &error, &written));
    CHECK_FALSE(written);
    std::filesystem::remove_all(root);
}

TEST_CASE("Primitives: creating one is a single undo step, duplicating copies it, clearAll empties "
          "the scene") {
    Fixture f;
    SceneEditing editing(f.world, f.types);
    editing.clearHistory();
    const Entity cube = editing.createPrimitive("Cube", primitiveGuid(PrimitiveKind::Cube));
    CHECK(f.world.registry().get<MeshRenderer>(cube).model == primitiveGuid(PrimitiveKind::Cube));
    CHECK(editing.historySize() == 1);
    const Entity copy = editing.duplicate(cube);
    REQUIRE(copy != entt::null);
    CHECK(f.world.registry().get<Name>(copy).value == "Cube (copy)");
    CHECK(f.world.registry().get<MeshRenderer>(copy).model == primitiveGuid(PrimitiveKind::Cube));
    CHECK(editing.undo()); // the duplicate
    CHECK(editing.undo()); // the cube
    CHECK(f.world.registry().view<MeshRenderer>().size() == 0);
    editing.createPrimitive("Plane", primitiveGuid(PrimitiveKind::Plane));
    editing.clearAll();
    CHECK(f.world.registry().view<MeshRenderer>().size() == 0);
    CHECK_FALSE(editing.canUndo());
}

TEST_CASE("Presets: each is one undo step and the player switches "
          "other cameras off and a solid primitive has a collider") {
    Fixture f;
    SceneEditing editing(f.world, f.types);
    editing.clearHistory();
    const Entity sphere = editing.createPrimitive("Sphere", primitiveGuid(PrimitiveKind::Sphere),
                                                  entt::null, true, true, false);
    CHECK(f.world.registry().get<Collider>(sphere).shape == ColliderShape::Sphere);
    const Entity plain = editing.createPrimitive("Cube", primitiveGuid(PrimitiveKind::Cube));
    CHECK_FALSE(f.world.registry().all_of<Collider>(plain));

    const Entity camera = editing.createPreset(EntityPreset::Camera);
    const Guid cameraId = f.world.registry().get<IdComponent>(camera).guid;
    CHECK(f.world.registry().get<CameraComponent>(camera).active);
    const Entity sun = editing.createPreset(EntityPreset::DirectionalLight);
    CHECK(f.world.registry().get<LightComponent>(sun).kind == LightKind::Directional);
    CHECK(f.world.registry().get<LightComponent>(editing.createPreset(EntityPreset::SpotLight)).kind ==
          LightKind::Spot);
    const size_t before = editing.historySize();
    const Entity player = editing.createPreset(EntityPreset::Player);
    CHECK(editing.historySize() == before + 1);
    CHECK(f.world.registry().get<CharacterController>(player).playerControlled);
    CHECK(f.world.registry().view<PlayerCamera>().size() == 1);
    CHECK_FALSE(f.world.registry().get<CameraComponent>(camera).active);
    CHECK(editing.undo()); // player and camera go together, the old camera comes back
    CHECK(f.world.registry().view<PlayerCamera>().size() == 0);
    CHECK(f.world.registry().get<CameraComponent>(editing.findById(cameraId)).active);
}
