#include "stok/core/frame_stats.hpp"
#include "stok/scene/data_reflection.hpp"

#include <doctest/doctest.h>

#include <string>
#include <vector>

// Task 8.4 (decision 063): data structs in the TypeRegistry, read from and written to JSON.

namespace {

enum class Team { Red, Blue, Green };

struct Wave {
    std::string enemy = "grunt";
    int count = 1;
    float delay = 0.0f;
    Team team = Team::Red;
};

struct Spawns {
    float interval = 2.0f;
    bool loop = false;
    glm::vec3 origin{0.0f, 1.0f, 0.0f};
    glm::quat facing{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec4 tint{1.0f, 0.5f, 0.25f, 1.0f};
    stok::Guid prefab;
    Wave first;
    std::vector<Wave> waves;
    std::vector<float> weights;
    std::vector<std::string> names;
};

struct Other {
    int x = 0;
};

struct Bad {
    std::vector<bool> flags;
    stok::Entity target = entt::null;
    std::vector<int> numbers;
    int n = 0;
};

void registerAll(stok::TypeRegistry &types) {
    stok::registerStruct<Wave>(types, "test.Wave")
        .field("enemy", &Wave::enemy)
        .field("count", &Wave::count).range(1, 100)
        .field("delay", &Wave::delay)
        .field("team", &Wave::team).enumNames({"Red", "Blue", "Green"});
    stok::registerStruct<Spawns>(types, "test.Spawns")
        .field("interval", &Spawns::interval).range(0.1, 60)
        .field("loop", &Spawns::loop)
        .field("origin", &Spawns::origin)
        .field("facing", &Spawns::facing)
        .field("tint", &Spawns::tint)
        .field("prefab", &Spawns::prefab)
        .nested("first", &Spawns::first, "test.Wave")
        .structList("waves", &Spawns::waves, "test.Wave")
        .list("weights", &Spawns::weights).range(0, 10)
        .list("names", &Spawns::names);
}

struct Fixture {
    stok::TypeRegistry types;
    Fixture() {
        registerAll(types);
        REQUIRE(types.errors().empty());
    }
    // the message of a failed read of `text` as a Spawns file called "data/spawns.json"
    std::string readError(const std::string &text, Spawns &out) {
        std::string error;
        CHECK_FALSE(stok::readData(types, "test.Spawns", text, "data/spawns.json", out, &error));
        return error;
    }
};

bool contains(const std::string &text, const char *part) {
    return text.find(part) != std::string::npos;
}

} // namespace

TEST_CASE("DataReflection: a struct with nested structs and lists survives write and read") {
    Fixture f;
    Spawns a;
    a.interval = 3.5f;
    a.loop = true;
    a.origin = {1.0f, 2.0f, 3.0f};
    a.facing = glm::quat(0.0f, 0.0f, 1.0f, 0.0f); // w, x, y, z
    a.tint = {0.1f, 0.2f, 0.3f, 0.4f};
    a.prefab = stok::Guid::generate();
    a.first.enemy = "boss";
    a.first.team = Team::Green;
    a.waves = {Wave{"imp", 5, 1.5f, Team::Blue}, Wave{"ogre", 2, 0.0f, Team::Red}};
    a.weights = {0.5f, 1.0f, 2.0f};
    a.names = {"a", "b"};

    std::string error;
    const std::string text = stok::writeData(f.types, "test.Spawns", a, &error);
    REQUIRE_MESSAGE(!text.empty(), error);
    CHECK(contains(text, "\"team\": \"Blue\""));               // enums by name
    CHECK(text.find("\"interval\"") < text.find("\"waves\"")); // registration order

    Spawns b;
    REQUIRE_MESSAGE(stok::readData(f.types, "test.Spawns", text, "round trip", b, &error), error);
    CHECK(b.interval == doctest::Approx(3.5f));
    CHECK(b.loop);
    CHECK(b.origin == a.origin);
    CHECK(b.facing == a.facing);
    CHECK(b.tint == a.tint);
    CHECK(b.prefab == a.prefab);
    CHECK(b.first.enemy == "boss");
    CHECK(b.first.team == Team::Green);
    REQUIRE(b.waves.size() == 2);
    CHECK(b.waves[0].enemy == "imp");
    CHECK(b.waves[0].count == 5);
    CHECK(b.waves[0].delay == doctest::Approx(1.5f));
    CHECK(b.waves[0].team == Team::Blue);
    CHECK(b.waves[1].enemy == "ogre");
    CHECK(b.weights == a.weights);
    CHECK(b.names == a.names);
    CHECK(stok::writeData(f.types, "test.Spawns", b, &error) == text); // the copy writes the same text
}

TEST_CASE("DataReflection: fields left out keep their value and a list in the file replaces the list") {
    Fixture f;
    Spawns s;
    s.interval = 9.0f;
    s.waves = {Wave{}, Wave{}, Wave{}};
    s.waves[0].count = 50;
    s.weights = {1.0f};
    std::string error;
    REQUIRE_MESSAGE(stok::readData(f.types, "test.Spawns", R"({"loop": true, "waves": [{"enemy": "x"}], "first": {"count": 7}})", "t", s, &error), error);
    CHECK(s.interval == doctest::Approx(9.0f)); // not in the file
    CHECK(s.loop);
    CHECK(s.weights.size() == 1);
    REQUIRE(s.waves.size() == 1); // replaced, not merged
    CHECK(s.waves[0].enemy == "x");
    CHECK(s.waves[0].count == 1); // the new element starts from the struct's defaults, not from the old element
    CHECK(s.first.count == 7);
    CHECK(s.first.enemy == "grunt");
}

TEST_CASE("DataReflection: errors name the file and the path of the field") {
    Fixture f;
    Spawns s;
    std::string e = f.readError(R"({"waves": [{"count": 3}, {"count": 4}, {"count": 500}]})", s);
    CHECK(contains(e, "data/spawns.json: waves[2].count: "));
    CHECK(contains(e, "outside the range"));

    e = f.readError(R"({"first": {"cuont": 3}})", s);
    CHECK(contains(e, "data/spawns.json: first.cuont: unknown field of 'test.Wave'"));
    CHECK(contains(e, "known: enemy, count, delay, team"));

    e = f.readError(R"({"interval": "fast"})", s);
    CHECK(contains(e, "data/spawns.json: interval: expects a number"));

    e = f.readError(R"({"waves": [{"team": "Purple"}]})", s);
    CHECK(contains(e, "waves[0].team: 'Purple' is not one of: Red, Blue, Green"));

    e = f.readError(R"({"weights": [1, 2, 20]})", s);
    CHECK(contains(e, "weights[2]: "));

    e = f.readError(R"({"origin": [1, 2]})", s);
    CHECK(contains(e, "origin: expects an array of 3 numbers"));

    e = f.readError(R"({"names": [1]})", s);
    CHECK(contains(e, "names[0]: expects a string"));

    e = f.readError(R"({"waves": {"a": 1}})", s);
    CHECK(contains(e, "waves: expects an array"));

    e = f.readError("[1, 2]", s);
    CHECK(contains(e, "data/spawns.json: expects an object"));

    e = f.readError(R"({"interval": )", s); // a truncated file
    CHECK(contains(e, "data/spawns.json: "));
    CHECK(contains(e, "parse error"));

    e = f.readError(R"({"first": {"count": 1.5}})", s);
    CHECK(contains(e, "first.count: expects an integer"));
}

TEST_CASE("DataReflection: a failed read changes nothing") {
    Fixture f;
    Spawns s;
    s.interval = 5.0f;
    s.waves = {Wave{"keep", 9, 0.0f, Team::Red}};
    f.readError(R"({"interval": 7, "waves": [{"count": 3}, {"count": 500}]})", s);
    CHECK(s.interval == doctest::Approx(5.0f));
    REQUIRE(s.waves.size() == 1);
    CHECK(s.waves[0].enemy == "keep");
}

TEST_CASE("DataReflection: unregistering a struct fails reads cleanly and the name can be registered again") {
    Fixture f;
    Spawns s;
    CHECK(f.types.removeStruct("test.Wave"));
    CHECK_FALSE(f.types.removeStruct("test.Wave"));
    const std::string e = f.readError(R"({"first": {"count": 3}})", s);
    CHECK(contains(e, "first: the struct 'test.Wave' is not registered"));
    std::string error;
    Wave w;
    CHECK_FALSE(stok::readData(f.types, "test.Wave", "{}", "w.json", w, &error));
    CHECK(contains(error, "w.json: the data struct 'test.Wave' is not registered"));

    stok::registerStruct<Wave>(f.types, "test.Wave").field("count", &Wave::count).range(1, 5); // the "new build" has fewer fields
    CHECK(f.types.errors().empty());
    CHECK(stok::readData(f.types, "test.Spawns", R"({"first": {"count": 3}})", "t", s, &error));
    CHECK(s.first.count == 3);
    CHECK_FALSE(stok::readData(f.types, "test.Spawns", R"({"first": {"enemy": "x"}})", "t", s, &error)); // the field is gone
    CHECK(f.types.structs().size() == 2);
}

TEST_CASE("DataReflection: registration mistakes are refused with a message") {
    stok::TypeRegistry types;
    CHECK_FALSE(stok::registerStruct<Wave>(types, "").valid());
    CHECK(stok::registerStruct<Wave>(types, "test.Wave").valid());
    CHECK_FALSE(stok::registerStruct<Wave>(types, "test.Wave").valid()); // duplicate
    CHECK(types.errors().size() == 2);

    // a nested struct that is not registered, one registered for another C++ type, and one that is fine
    stok::registerStruct<Spawns>(types, "test.Spawns").nested("first", &Spawns::first, "test.Missing");
    CHECK(contains(types.errors().back(), "'test.Missing' is not registered"));
    stok::registerStruct<Other>(types, "test.Other").field("x", &Other::x);
    stok::registerStruct<Spawns>(types, "test.Spawns3").nested("first", &Spawns::first, "test.Other");
    CHECK(contains(types.errors().back(), "another C++ type"));
    const size_t before = types.errors().size();
    stok::registerStruct<Spawns>(types, "test.Spawns2").nested("first", &Spawns::first, "test.Wave");
    CHECK(types.errors().size() == before);

    // unsupported members and a duplicate field
    stok::registerStruct<Bad>(types, "test.Bad")
        .field("target", &Bad::target)
        .list("numbers", &Bad::numbers)
        .field("n", &Bad::n)
        .field("n", &Bad::n);
    CHECK(contains(types.errors().back(), "'n' is registered twice"));
    const stok::DataTypeInfo *bad = types.findStruct("test.Bad");
    REQUIRE(bad != nullptr);
    CHECK(bad->fields.size() == 2); // numbers, n: the Entity field was refused
    stok::registerStruct<Bad>(types, "test.Bad2").list("flags", &Bad::flags);
    CHECK(contains(types.errors().back(), "'flags'"));

    // an attribute with nothing before it
    stok::registerStruct<Other>(types, "test.Other2").range(0, 1);
    CHECK(contains(types.errors().back(), "attribute 'range'"));
}

TEST_CASE("DataReflection: reading with the wrong C++ type is refused and stats count reads") {
    Fixture f;
    Wave w;
    std::string error;
    CHECK_FALSE(stok::readData(f.types, "test.Spawns", "{}", "x.json", w, &error));
    CHECK(contains(error, "another C++ type"));
    CHECK(stok::readData(f.types, "test.Wave", R"({"count": 4})", "x.json", w, &error));
    CHECK(w.count == 4);

    stok::FrameStats stats;
    f.types.publishStats(stats);
    CHECK(stats.counters().at("scene.reflection.structs") == 2);
    CHECK(stats.counters().at("data.reads") >= 1);
}
