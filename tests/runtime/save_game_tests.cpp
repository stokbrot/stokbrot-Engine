// Task 9.7: save games. A SaveGame on a plain World and a temp user:// folder; the whole-process behaviour is in tests/save_scenario.py.
#include "stok/core/frame_stats.hpp"
#include "stok/core/vfs.hpp"
#include "stok/runtime/save_game.hpp"
#include "stok/scene/components.hpp"
#include "stok/scene/reflection.hpp"
#include "stok/scene/world.hpp"

#include <doctest/doctest.h>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

namespace {

using namespace stok;
namespace fs = std::filesystem;

struct TempDir {
    fs::path path;
    TempDir() {
        static std::atomic<int> counter{0};
        path = fs::temp_directory_path() / ("stok_save_test_" + std::to_string(counter++) + "_" +
                                            std::to_string(fs::file_time_type::clock::now().time_since_epoch().count()));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

struct Fixture {
    TempDir dir;
    Vfs vfs;
    TypeRegistry registry;
    World world;
    SaveGame saves;

    Fixture() : saves(world, (registerBuiltinComponents(registry), registry), vfs) {
        std::string error;
        REQUIRE_MESSAGE(vfs.mountFolder("user", dir.path, 0, true, &error), error);
    }

    Entity make(const std::string &name, const glm::vec3 &position, bool saved) {
        const Entity e = world.create();
        world.registry().emplace<Name>(e, Name{name});
        world.registry().emplace<Transform>(e, Transform{.position = position});
        if (saved) {
            world.registry().emplace<Saved>(e);
        }
        return e;
    }

    Entity find(const std::string &name) {
        for (const Entity e : world.registry().view<Name>()) {
            if (world.registry().get<Name>(e).value == name) {
                return e;
            }
        }
        return entt::null;
    }

    fs::path file(const std::string &slot) const { return dir.path / "saves" / (slot + ".save"); }

    void write(const std::string &slot, const std::string &text) {
        fs::create_directories(dir.path / "saves");
        std::ofstream(file(slot), std::ios::binary) << text;
    }

    std::string read(const std::string &slot) const {
        std::ifstream in(file(slot), std::ios::binary);
        std::stringstream text;
        text << in.rdbuf();
        return text.str();
    }
};

bool contains(const std::string &text, const std::string &part) { return text.find(part) != std::string::npos; }

} // namespace

TEST_CASE("SaveGame: slot names are limited to safe characters") {
    CHECK(validSaveSlot("checkpoint"));
    CHECK(validSaveSlot("slot-1_b"));
    CHECK_FALSE(validSaveSlot(""));
    CHECK_FALSE(validSaveSlot("../escape"));
    CHECK_FALSE(validSaveSlot("a b"));
    CHECK_FALSE(validSaveSlot("a/b"));
    CHECK_FALSE(validSaveSlot(std::string(33, 'a')));
}

TEST_CASE("SaveGame: a round trip restores the saved entities and the progress and leaves the others alone") {
    Fixture f;
    const Entity player = f.make("player", {1, 2, 3}, true);
    f.make("rock", {9, 9, 9}, false);
    std::string error;
    REQUIRE_MESSAGE(f.saves.save("checkpoint", {.level = "level", .progress = {{"checkpoints", "2"}}}, &error), error);
    CHECK(f.saves.exists("checkpoint"));
    CHECK_FALSE(f.saves.exists("other"));
    const auto header = f.saves.header("checkpoint", &error);
    REQUIRE_MESSAGE(header.has_value(), error);
    CHECK(header->version == SAVE_VERSION);
    CHECK(header->level == "level");
    CHECK(header->slot == "checkpoint");
    CHECK(header->unixTime > 0);

    f.world.registry().get<Transform>(player).position = {-5, 0, 0};            // the player moved on
    f.world.registry().get<Transform>(f.find("rock")).position = {7, 7, 7};     // not saved: stays as it is now
    f.make("extra", {0, 0, 0}, true);                                            // saved tag but made after the save: gone after the load

    SaveData loaded;
    REQUIRE_MESSAGE(f.saves.load("checkpoint", &loaded, &error), error);
    CHECK(loaded.level == "level");
    CHECK(loaded.progress.at("checkpoints") == "2");
    const Entity back = f.find("player");
    REQUIRE(back != entt::null);
    CHECK(f.world.registry().get<Transform>(back).position == glm::vec3(1, 2, 3));
    CHECK(f.world.registry().get<Transform>(f.find("rock")).position == glm::vec3(7, 7, 7));
    CHECK(f.find("extra") == entt::null);
    CHECK(f.world.registry().all_of<Saved>(back));

    FrameStats stats;
    f.saves.publishStats(stats);
    CHECK(f.saves.stats().saves == 1);
    CHECK(f.saves.stats().loads == 1);
    CHECK(f.saves.stats().refused == 0);
    CHECK(f.saves.stats().entitiesSaved == 1);
    CHECK(f.saves.stats().entitiesLoaded == 1);
}

TEST_CASE("SaveGame: a version 0 file is migrated and loads") {
    Fixture f;
    f.make("old", {0, 0, 0}, true);
    std::string error;
    REQUIRE(f.saves.save("v1", {}, &error));
    // build the version 0 layout from the version 1 file: entities at the top level, progress under "state"
    const std::string v1 = f.read("v1");
    const size_t scene = v1.find("\"entities\"");
    REQUIRE(scene != std::string::npos);
    const size_t open = v1.find('[', scene);
    int depth = 0;
    size_t close = open;
    for (; close < v1.size(); ++close) {
        depth += v1[close] == '[' ? 1 : v1[close] == ']' ? -1 : 0;
        if (depth == 0) {
            break;
        }
    }
    const std::string entities = v1.substr(open, close - open + 1);
    f.write("v0", R"({"format":"stok.save","version":0,"level":"old_level","state":{"checkpoints":"4"},"entities":)" + entities + "}");

    int from = -1;
    const auto migrated = migrateSaveText(f.read("v0"), "v0.save", &from, &error);
    REQUIRE_MESSAGE(migrated.has_value(), error);
    CHECK(from == 0);
    CHECK(contains(*migrated, "\"version\": 1"));
    CHECK(contains(*migrated, "\"progress\""));

    f.world.destroy(f.find("old"));
    SaveData loaded;
    REQUIRE_MESSAGE(f.saves.load("v0", &loaded, &error), error);
    CHECK(loaded.level == "old_level");
    CHECK(loaded.progress.at("checkpoints") == "4");
    CHECK(f.find("old") != entt::null);
    CHECK(f.saves.stats().migrations == 1);
}

TEST_CASE("SaveGame: a corrupt, foreign or newer file is refused and the world stays as it was") {
    Fixture f;
    f.make("player", {1, 1, 1}, true);
    std::string error;
    f.write("garbage", "this is {not json");
    f.write("foreign", R"({"format":"something.else","version":1})");
    f.write("newer", R"({"format":"stok.save","version":99,"scene":{}})");
    f.write("noscene", R"({"format":"stok.save","version":1})");
    f.write("badscene", R"({"format":"stok.save","version":1,"progress":{},"scene":{"format":"stok.scene","version":1,"entities":[{"id":"zz","components":{"NoSuchComponent":{}}}]}})");
    f.write("badprogress", R"({"format":"stok.save","version":1,"progress":{"a":3},"scene":{"format":"stok.scene","version":1,"entities":[]}})");

    int64_t refused = 0;
    for (const char *slot : {"garbage", "foreign", "newer", "noscene", "badscene", "badprogress", "missing", "../x"}) {
        SaveData data;
        data.level = "untouched";
        error.clear();
        CHECK_FALSE_MESSAGE(f.saves.load(slot, &data, &error), slot);
        CHECK_MESSAGE(!error.empty(), slot);
        CHECK(data.level == "untouched");
        ++refused;
        const Entity player = f.find("player");
        REQUIRE_MESSAGE(player != entt::null, slot);
        CHECK(f.world.registry().get<Transform>(player).position == glm::vec3(1, 1, 1));
    }
    CHECK(f.saves.stats().refused == refused);
    CHECK(f.saves.stats().loads == 0);

    error.clear();
    CHECK_FALSE(f.saves.load("newer", nullptr, &error));
    CHECK(contains(error, "newer"));
    CHECK(contains(error, "newer.save"));
}
