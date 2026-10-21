// Task 4.4: the reflection registry.
#include "stok/core/frame_stats.hpp"
#include "stok/scene/components.hpp"
#include "stok/scene/reflection.hpp"

#include <doctest/doctest.h>

#include <string>

using namespace stok;

namespace {

enum class Mode : uint8_t { Idle, Run, Jump };

struct Probe {
    bool flag = false;
    int32_t count = 3;
    uint8_t small = 1;
    float speed = 2.0f;
    glm::vec3 where{1, 2, 3};
    glm::vec4 tint{1, 0, 0, 1};
    glm::quat turn{1, 0, 0, 0};
    std::string label = "a";
    Guid asset;
    Entity target = entt::null;
    Mode mode = Mode::Idle;
};

struct NotSupported {
    std::vector<int> list;
    glm::mat4 matrix{1.0f};
};

struct Marker {};

void fillRegistry(TypeRegistry &registry) {
    registry.registerComponent<Probe>("test.Probe")
        .field("flag", &Probe::flag)
        .field("count", &Probe::count).range(0, 10).step(1).displayName("Count").tooltip("how many")
        .field("small", &Probe::small)
        .field("speed", &Probe::speed).range(0.5, 4.0).hidden()
        .field("where", &Probe::where).asColor()
        .field("tint", &Probe::tint)
        .field("turn", &Probe::turn)
        .field("label", &Probe::label).readOnly()
        .field("asset", &Probe::asset).assetType("texture")
        .field("target", &Probe::target)
        .field("mode", &Probe::mode).enumNames({"Idle", "Run", "Jump"});
    registry.registerComponent<Marker>("test.Marker");
}

} // namespace

TEST_CASE("Reflection: names, fields, types and attributes can be queried") {
    TypeRegistry registry;
    fillRegistry(registry);
    CHECK(registry.errors().empty());
    const ComponentInfo *probe = registry.find("test.Probe");
    REQUIRE(probe != nullptr);
    CHECK(probe->fields.size() == 11);
    CHECK_FALSE(probe->isTag);
    CHECK(registry.find("test.Nope") == nullptr);

    const FieldType expected[] = {FieldType::Bool, FieldType::Int,   FieldType::Int,    FieldType::Float,     FieldType::Vec3,  FieldType::Color,
                                  FieldType::Quat, FieldType::String, FieldType::Guid,  FieldType::EntityRef, FieldType::Enum};
    for (size_t i = 0; i < 11; ++i) {
        CHECK(probe->fields[i].type == expected[i]);
    }
    const FieldInfo *count = probe->findField("count");
    REQUIRE(count != nullptr);
    CHECK(count->displayName == "Count");
    CHECK(count->tooltip == "how many");
    CHECK(count->min == 0.0);
    CHECK(count->max == 10.0);
    CHECK(count->step == 1.0);
    CHECK(probe->findField("speed")->hidden);
    CHECK(probe->findField("label")->readOnly);
    CHECK(probe->findField("where")->isColor);
    CHECK(probe->findField("asset")->assetType == "texture");
    CHECK(probe->findField("mode")->enumNames == std::vector<std::string>{"Idle", "Run", "Jump"});
    CHECK(probe->findField("flag")->displayName == "flag"); // defaults to the name
    CHECK(probe->findField("missing") == nullptr);
    CHECK(registry.find("test.Marker")->isTag);
    CHECK(std::string(fieldTypeName(FieldType::EntityRef)) == "entity");

    const auto list = registry.components();
    REQUIRE(list.size() == 2);
    CHECK(list[0]->name == "test.Probe"); // registration order
    CHECK(list[1]->name == "test.Marker");
}

TEST_CASE("Reflection: duplicate names and unsupported field types are refused with a message") {
    TypeRegistry registry;
    auto first = registry.registerComponent<Probe>("test.Probe");
    CHECK(first.valid());
    auto duplicate = registry.registerComponent<Probe>("test.Probe");
    CHECK_FALSE(duplicate.valid());
    duplicate.field("flag", &Probe::flag).range(0, 1); // harmless on a refused component
    auto unnamed = registry.registerComponent<Probe>("");
    CHECK_FALSE(unnamed.valid());

    registry.registerComponent<NotSupported>("test.NotSupported")
        .field("list", &NotSupported::list)
        .range(0, 1) // the attribute after a refused field has nothing to apply to
        .field("matrix", &NotSupported::matrix);
    CHECK(registry.find("test.NotSupported")->fields.empty());

    first.field("flag", &Probe::flag).field("flag", &Probe::flag); // registered twice
    CHECK(registry.find("test.Probe")->fields.size() == 1);

    REQUIRE(registry.errors().size() == 6);
    CHECK(registry.errors()[0].find("already registered") != std::string::npos);
    CHECK(registry.errors()[1].find("needs a name") != std::string::npos);
    CHECK(registry.errors()[2].find("'list'") != std::string::npos);
    CHECK(registry.errors()[3].find("no field before it") != std::string::npos);
    CHECK(registry.errors()[4].find("'matrix'") != std::string::npos);
    CHECK(registry.errors()[5].find("twice") != std::string::npos);
    FrameStats stats;
    registry.publishStats(stats); // counters only; must not throw
}

TEST_CASE("Reflection: fields are read and written on a live entity") {
    TypeRegistry registry;
    fillRegistry(registry);
    World world;
    const Entity e = world.create();
    world.registry().emplace<Probe>(e);
    std::string error;

    CHECK(std::get<int64_t>(*registry.getField(world.registry(), e, "test.Probe", "count", &error)) == 3);
    CHECK(registry.setField(world.registry(), e, "test.Probe", "count", int64_t{7}, &error));
    CHECK(world.registry().get<Probe>(e).count == 7);
    CHECK(registry.setField(world.registry(), e, "test.Probe", "flag", true, &error));
    CHECK(world.registry().get<Probe>(e).flag);
    CHECK(registry.setField(world.registry(), e, "test.Probe", "speed", 3.5f, &error));
    CHECK(world.registry().get<Probe>(e).speed == 3.5f);
    CHECK(registry.setField(world.registry(), e, "test.Probe", "where", glm::vec3(9, 8, 7), &error));
    CHECK(world.registry().get<Probe>(e).where == glm::vec3(9, 8, 7));
    CHECK(registry.setField(world.registry(), e, "test.Probe", "tint", glm::vec4(0, 1, 0, 1), &error));
    CHECK(registry.setField(world.registry(), e, "test.Probe", "turn", glm::angleAxis(1.0f, glm::vec3(0, 1, 0)), &error));
    const Guid guid = Guid::generate();
    CHECK(registry.setField(world.registry(), e, "test.Probe", "asset", guid, &error));
    CHECK(world.registry().get<Probe>(e).asset == guid);
    const Entity other = world.create();
    CHECK(registry.setField(world.registry(), e, "test.Probe", "target", other, &error));
    CHECK(world.registry().get<Probe>(e).target == other);
    CHECK(registry.setField(world.registry(), e, "test.Probe", "mode", int64_t{2}, &error));
    CHECK(world.registry().get<Probe>(e).mode == Mode::Jump);
    CHECK(std::get<glm::vec3>(*registry.getField(world.registry(), e, "test.Probe", "where", &error)) == glm::vec3(9, 8, 7));
    CHECK(std::get<int64_t>(*registry.getField(world.registry(), e, "test.Probe", "mode", &error)) == 2);
}

TEST_CASE("Reflection: bad reads and writes are refused and change nothing") {
    TypeRegistry registry;
    fillRegistry(registry);
    World world;
    const Entity e = world.create();
    world.registry().emplace<Probe>(e);
    const Entity plain = world.create();
    std::string error;

    CHECK_FALSE(registry.setField(world.registry(), e, "test.Probe", "count", int64_t{11}, &error)); // above the range
    CHECK(error.find("outside the range") != std::string::npos);
    CHECK_FALSE(registry.setField(world.registry(), e, "test.Probe", "count", int64_t{-1}, &error));
    CHECK_FALSE(registry.setField(world.registry(), e, "test.Probe", "speed", 0.1f, &error));
    CHECK_FALSE(registry.setField(world.registry(), e, "test.Probe", "count", 3.0f, &error)); // a float for an integer
    CHECK(error.find("expects an integer") != std::string::npos);
    CHECK_FALSE(registry.setField(world.registry(), e, "test.Probe", "flag", int64_t{1}, &error));
    CHECK(error.find("expects a bool") != std::string::npos);
    CHECK_FALSE(registry.setField(world.registry(), e, "test.Probe", "small", int64_t{300}, &error)); // does not fit uint8
    CHECK(error.find("does not fit") != std::string::npos);
    CHECK_FALSE(registry.setField(world.registry(), e, "test.Probe", "small", int64_t{-1}, &error));
    CHECK_FALSE(registry.setField(world.registry(), e, "test.Probe", "label", std::string("b"), &error)); // read-only
    CHECK(error.find("read-only") != std::string::npos);
    CHECK_FALSE(registry.setField(world.registry(), e, "test.Probe", "mode", int64_t{3}, &error)); // past the names
    CHECK(error.find("enum index") != std::string::npos);
    CHECK_FALSE(registry.setField(world.registry(), e, "test.Probe", "nope", true, &error));
    CHECK(error.find("no field 'nope'") != std::string::npos);
    CHECK_FALSE(registry.setField(world.registry(), e, "test.Nope", "flag", true, &error));
    CHECK(error.find("unknown component") != std::string::npos);
    CHECK_FALSE(registry.setField(world.registry(), plain, "test.Probe", "flag", true, &error));
    CHECK(error.find("has no 'test.Probe'") != std::string::npos);
    CHECK_FALSE(registry.getField(world.registry(), plain, "test.Probe", "flag", &error).has_value());
    world.destroy(plain);
    CHECK_FALSE(registry.setField(world.registry(), plain, "test.Probe", "flag", true, &error));
    CHECK(error.find("not alive") != std::string::npos);

    const Probe &probe = world.registry().get<Probe>(e);
    CHECK(probe.count == 3);
    CHECK(probe.speed == 2.0f);
    CHECK(probe.small == 1);
    CHECK(probe.label == "a");
    CHECK(probe.mode == Mode::Idle);
}

TEST_CASE("Reflection: components can be added, removed and tested through the registry") {
    TypeRegistry registry;
    fillRegistry(registry);
    World world;
    const Entity e = world.create();
    const ComponentInfo *probe = registry.find("test.Probe");
    const ComponentInfo *marker = registry.find("test.Marker");
    CHECK_FALSE(probe->has(world.registry(), e));
    probe->add(world.registry(), e);
    marker->add(world.registry(), e);
    CHECK(probe->has(world.registry(), e));
    CHECK(marker->has(world.registry(), e));
    CHECK(marker->getConst(world.registry(), e) != nullptr);
    probe->remove(world.registry(), e);
    marker->remove(world.registry(), e);
    CHECK_FALSE(probe->has(world.registry(), e));
    CHECK(marker->getConst(world.registry(), e) == nullptr);
}

TEST_CASE("Reflection: the built-in components are registered and work on real components") {
    TypeRegistry registry;
    registerBuiltinComponents(registry);
    CHECK(registry.errors().empty());
    for (const char *name : {"Name", "Id", "Transform", "MeshRenderer", "Camera", "Light", "Static"}) {
        CHECK_MESSAGE(registry.find(name) != nullptr, name);
    }
    CHECK(registry.find("Transform")->fields.size() == 3);
    CHECK(registry.find("MeshRenderer")->findField("model")->assetType == "model");

    World world;
    const Entity e = world.create();
    world.registry().emplace<Transform>(e);
    world.registry().emplace<LightComponent>(e);
    std::string error;
    CHECK(registry.setField(world.registry(), e, "Transform", "position", glm::vec3(1, 2, 3), &error));
    CHECK(world.registry().get<Transform>(e).position == glm::vec3(1, 2, 3));
    CHECK(registry.setField(world.registry(), e, "Light", "kind", int64_t{2}, &error));
    CHECK(world.registry().get<LightComponent>(e).kind == LightKind::Spot);
    CHECK_FALSE(registry.setField(world.registry(), e, "Light", "kind", int64_t{3}, &error));
    CHECK_FALSE(registry.setField(world.registry(), e, "Light", "intensity", -1.0f, &error));
}
