#include "fps_game/data.hpp"
#include "stok/core/frame_stats.hpp"
#include "stok/core/vfs.hpp"
#include "stok/game/data_store.hpp"

#include <doctest/doctest.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

// Task 8.5 (decision 064): data files in project://data, loaded through reflection and reloaded when they change.

namespace {

namespace fs = std::filesystem;

struct Limits {
    int maxHits = 3;
    float window = 1.5f;
};

struct Rules {
    std::string title = "none";
    Limits limits;
    std::vector<Limits> tiers;
};

struct Other {
    int x = 0;
};

// A project folder in the temp directory with a data/ folder, mounted as project://.
struct DataFixture {
    fs::path root;
    stok::Vfs vfs;
    stok::TypeRegistry types;

    DataFixture() {
        static std::atomic<int> serial{0};
        root = fs::temp_directory_path() / ("stok_data_store_" + std::to_string(serial++) + "_" + std::to_string(reinterpret_cast<uintptr_t>(this) & 0xffff));
        fs::remove_all(root);
        fs::create_directories(root / "data");
        std::string error;
        REQUIRE_MESSAGE(vfs.mountFolder("project", root, 0, false, &error), error);
        stok::registerStruct<Limits>(types, "test.Limits").field("maxHits", &Limits::maxHits).range(1, 100).field("window", &Limits::window);
        stok::registerStruct<Rules>(types, "test.Rules")
            .field("title", &Rules::title)
            .nested("limits", &Rules::limits, "test.Limits")
            .structList("tiers", &Rules::tiers, "test.Limits");
        stok::registerStruct<Other>(types, "test.Other").field("x", &Other::x);
        REQUIRE(types.errors().empty());
    }
    ~DataFixture() { fs::remove_all(root); }

    void write(const std::string &name, const std::string &text) {
        std::ofstream(root / "data" / name, std::ios::binary | std::ios::trunc) << text;
    }
};

bool contains(const std::string &text, const char *part) {
    return text.find(part) != std::string::npos;
}

} // namespace

TEST_CASE("DataStore: files are loaded by their name and their $type") {
    DataFixture f;
    f.write("rules.json", R"({"$type": "test.Rules", "title": "A", "limits": {"maxHits": 9}, "tiers": [{"maxHits": 2}, {"window": 4}]})");
    f.write("other.json", R"({"$type": "test.Other", "x": 5})");
    f.write("notes.txt", "not data");
    stok::DataStore store(f.types, f.vfs);
    CHECK(store.scan() == 2);
    CHECK(store.fileCount() == 2);
    const Rules *rules = store.get<Rules>("rules");
    REQUIRE(rules != nullptr);
    CHECK(rules->title == "A");
    CHECK(rules->limits.maxHits == 9);
    CHECK(rules->limits.window == doctest::Approx(1.5f)); // not in the file: the struct's default
    REQUIRE(rules->tiers.size() == 2);
    CHECK(rules->tiers[1].window == doctest::Approx(4.0f));
    CHECK(store.get<Other>("other")->x == 5);
    CHECK(store.get<Other>("rules") == nullptr); // wrong type
    CHECK(store.get<Rules>("missing") == nullptr);
    CHECK(store.errors().empty());
    CHECK(store.scan() == 0); // nothing changed
}

TEST_CASE("DataStore: a changed file is reloaded into the same object") {
    DataFixture f;
    f.write("rules.json", R"({"$type": "test.Rules", "title": "first"})");
    stok::DataStore store(f.types, f.vfs);
    store.setPollInterval(0);
    store.scan();
    const Rules *before = store.get<Rules>("rules");
    REQUIRE(before != nullptr);
    CHECK(before->title == "first");

    f.write("rules.json", R"({"$type": "test.Rules", "title": "second one", "tiers": [{}]})");
    CHECK(store.poll() == 1);
    const Rules *after = store.get<Rules>("rules");
    CHECK(after == before); // the address of the running data stays
    CHECK(after->title == "second one");
    CHECK(after->tiers.size() == 1);

    f.write("rules.json", R"({"$type": "test.Rules"})"); // a field left out has the default again, not the old value
    CHECK(store.poll() == 1);
    CHECK(store.get<Rules>("rules")->title == "none");
    CHECK(store.get<Rules>("rules")->tiers.empty());

    stok::FrameStats stats;
    store.publishStats(stats);
    CHECK(stats.counters().at("data.reloads") == 2);
    CHECK(stats.counters().at("data.reload_failures") == 0);
}

TEST_CASE("DataStore: a broken file keeps the last good data and reports file and field") {
    DataFixture f;
    f.write("rules.json", R"({"$type": "test.Rules", "title": "good", "limits": {"maxHits": 4}})");
    stok::DataStore store(f.types, f.vfs);
    store.setPollInterval(0);
    store.scan();

    f.write("rules.json", R"({"$type": "test.Rules", "title": "bad", "tiers": [{"maxHits": 2}, {"maxHits": 500}]})");
    CHECK(store.poll() == 0);
    REQUIRE(store.get<Rules>("rules") != nullptr);
    CHECK(store.get<Rules>("rules")->title == "good"); // nothing of the broken file leaked in
    CHECK(store.get<Rules>("rules")->tiers.empty());
    REQUIRE(store.errors().size() == 1);
    CHECK(store.errors()[0].first == "rules");
    CHECK(contains(store.errors()[0].second, "project://data/rules.json: tiers[1].maxHits: the value is outside the range"));
    CHECK(store.poll() == 0); // not read again while it is unchanged: one failure, not one per poll
    stok::FrameStats stats;
    store.publishStats(stats);
    CHECK(stats.counters().at("data.reload_failures") == 1);
    CHECK(stats.counters().at("data.errors") == 1);

    f.write("rules.json", R"({"$type": "test.Rules", "title": )"); // a syntax error (a file cut off in the middle)
    CHECK(store.poll() == 0);
    CHECK(contains(store.errors()[0].second, "project://data/rules.json"));
    CHECK(store.get<Rules>("rules")->title == "good");

    f.write("rules.json", R"({"$type": "test.Rules", "title": "fixed again", "limits": {"maxHits": 6}})"); // the fix is picked up, the error is gone
    CHECK(store.poll() == 1);
    CHECK(store.get<Rules>("rules")->title == "fixed again");
    CHECK(store.errors().empty());
}

TEST_CASE("DataStore: a missing or unknown $type is reported and a first read that fails leaves no data") {
    DataFixture f;
    f.write("a.json", R"({"title": "no type"})");
    f.write("b.json", R"({"$type": "test.Nope"})");
    f.write("c.json", "[1, 2]");
    f.write("d.json", R"({"$type": "test.Rules", "titel": "typo"})");
    stok::DataStore store(f.types, f.vfs);
    CHECK(store.scan() == 0);
    CHECK(store.loadedCount() == 0);
    const auto errors = store.errors();
    REQUIRE(errors.size() == 4);
    CHECK(contains(errors[0].second, "project://data/a.json: $type: expects the name"));
    CHECK(contains(errors[1].second, "project://data/b.json: $type: 'test.Nope' is not a registered data struct"));
    CHECK(contains(errors[2].second, "project://data/c.json: expects an object"));
    CHECK(contains(errors[3].second, "project://data/d.json: titel: unknown field of 'test.Rules'"));
}

TEST_CASE("DataStore: new files appear while it runs and no data folder is fine") {
    DataFixture f;
    fs::remove_all(f.root / "data");
    stok::DataStore store(f.types, f.vfs);
    store.setPollInterval(0);
    CHECK(store.scan() == 0);
    fs::create_directories(f.root / "data");
    f.write("late.json", R"({"$type": "test.Other", "x": 8})");
    CHECK(store.poll() == 1);
    REQUIRE(store.get<Other>("late") != nullptr);
    CHECK(store.get<Other>("late")->x == 8);
}

TEST_CASE("DataStore: suspend drops the objects and resume reads the files again, also for a struct registered anew") {
    DataFixture f;
    f.write("rules.json", R"({"$type": "test.Rules", "title": "kept in the file"})");
    f.write("other.json", R"({"$type": "test.Other", "x": 2})");
    stok::DataStore store(f.types, f.vfs);
    store.scan();
    REQUIRE(store.loadedCount() == 2);

    store.suspend(); // what the program does before a module reload
    CHECK(store.loadedCount() == 0);
    CHECK(store.get<Other>("other") == nullptr);
    CHECK(f.types.removeStruct("test.Other")); // the module and its struct are gone ...
    store.resume();
    CHECK(store.get<Rules>("rules")->title == "kept in the file");
    CHECK(store.get<Other>("other") == nullptr); // ... so this file is reported, the rest carries on
    REQUIRE(store.errors().size() == 1);
    CHECK(contains(store.errors()[0].second, "project://data/other.json: $type: 'test.Other' is not a registered data struct"));

    stok::registerStruct<Other>(f.types, "test.Other").field("x", &Other::x); // ... and the new build brings it back
    store.suspend();
    store.resume();
    REQUIRE(store.get<Other>("other") != nullptr);
    CHECK(store.get<Other>("other")->x == 2);
    CHECK(store.errors().empty());
}

TEST_CASE("DataStore: systems find the store through the world") {
    DataFixture f;
    stok::World world;
    CHECK(stok::dataStore(world) == nullptr);
    stok::DataStore store(f.types, f.vfs);
    stok::attachDataStore(world, &store);
    CHECK(stok::dataStore(world) == &store);
    stok::attachDataStore(world, nullptr);
    CHECK(stok::dataStore(world) == nullptr);
}

TEST_CASE("DataStore: the data files of fps_game load against its registered structs") {
    stok::Vfs vfs;
    std::string error;
    REQUIRE_MESSAGE(vfs.mountFolder("project", STOK_TEST_FPS_GAME_PROJECT, 0, false, &error), error);
    stok::TypeRegistry types;
    fps_game::registerData(types);
    REQUIRE(types.errors().empty());
    stok::DataStore store(types, vfs);
    store.scan();
    for (const auto &[name, message] : store.errors()) {
        FAIL_CHECK(name << ": " << message);
    }
    const fps_game::Tuning *tuning = store.get<fps_game::Tuning>("tuning");
    REQUIRE(tuning != nullptr);
    CHECK(tuning->maxHealth == doctest::Approx(100.0f));
    const fps_game::SpawnTable *table = store.get<fps_game::SpawnTable>("spawn_table");
    REQUIRE(table != nullptr);
    REQUIRE(table->waves.size() == 2);
    CHECK(table->waves[1].enemy == "ambush_b");
}
