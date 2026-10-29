#include "stok/core/frame_stats.hpp"
#include "stok/core/localization.hpp"
#include "stok/core/vfs.hpp"

#include <doctest/doctest.h>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <string>

// Task 13.8 (decision 127): string tables in project://loc.

namespace {

namespace fs = std::filesystem;

struct LocFixture {
    fs::path root;
    stok::Vfs vfs;

    LocFixture() {
        static std::atomic<int> serial{0};
        root = fs::temp_directory_path() / ("stok_loc_" + std::to_string(serial++) + "_" + std::to_string(reinterpret_cast<uintptr_t>(this) & 0xffff));
        fs::remove_all(root);
        fs::create_directories(root / "loc");
        std::string error;
        REQUIRE_MESSAGE(vfs.mountFolder("project", root, 0, false, &error), error);
        write("en.json", R"({"menu.start": "Start", "menu.quit": "Quit", "only.en": "English only", "ammo": "Ammo {0} / {1}",
                             "enemies.one": "{0} enemy", "enemies.other": "{0} enemies", "braces": "{{x}} {0}"})");
        write("de.json", R"({"menu.start": "Starten", "menu.quit": "Beenden", "ammo": "Munition {0} / {1}",
                             "enemies.one": "{0} Gegner", "enemies.other": "{0} Gegner"})");
    }
    ~LocFixture() { fs::remove_all(root); }

    void write(const std::string &name, const std::string &text) {
        std::ofstream(root / "loc" / name, std::ios::binary | std::ios::trunc) << text;
    }
};

} // namespace

TEST_CASE("Loc: lookup in the active language") {
    LocFixture f;
    stok::Localization loc(f.vfs);
    std::string error;
    REQUIRE_MESSAGE(loc.setLanguage("de", &error), error);
    CHECK(loc.tr("menu.start") == "Starten");
    CHECK(loc.tr("menu.quit") == "Beenden");
    CHECK(loc.language() == "de");
    CHECK(loc.languages() == std::vector<std::string>{"de", "en"});
}

TEST_CASE("Loc: a key missing from the language falls back, then shows the key once") {
    LocFixture f;
    stok::Localization loc(f.vfs);
    REQUIRE(loc.setLanguage("de", nullptr));
    CHECK(loc.tr("only.en") == "English only");
    CHECK(loc.tr("no.such.key") == "no.such.key");
    CHECK(loc.tr("no.such.key") == "no.such.key");
    stok::FrameStats stats;
    loc.publishStats(stats);
    CHECK(stats.counters().at("loc.missing") == 1); // counted once, not per lookup
    CHECK(stats.counters().at("loc.keys") == 5);
}

TEST_CASE("Loc: placeholders and braces") {
    LocFixture f;
    stok::Localization loc(f.vfs);
    REQUIRE(loc.setLanguage("de", nullptr));
    CHECK(loc.tr("ammo", {"12", "90"}) == "Munition 12 / 90");
    CHECK(loc.tr("ammo", {"12"}) == "Munition 12 / {1}"); // a missing argument stays as written
    REQUIRE(loc.setLanguage("en", nullptr));
    CHECK(loc.tr("braces", {"7"}) == "{x} 7");
    CHECK(stok::Localization::format("a {0} b {0}", {"x"}) == "a x b x");
}

TEST_CASE("Loc: plural forms") {
    LocFixture f;
    stok::Localization loc(f.vfs);
    REQUIRE(loc.setLanguage("en", nullptr));
    CHECK(loc.trPlural("enemies", 1) == "1 enemy");
    CHECK(loc.trPlural("enemies", 0) == "0 enemies");
    CHECK(loc.trPlural("enemies", 5) == "5 enemies");
}

TEST_CASE("Loc: bad JSON is refused and the running language stays") {
    LocFixture f;
    stok::Localization loc(f.vfs);
    REQUIRE(loc.setLanguage("de", nullptr));
    const uint64_t revision = loc.revision();
    f.write("fr.json", "{ not json");
    f.write("es.json", R"(["a", "b"])");
    f.write("it.json", R"({"a": 5})");
    std::string error;
    CHECK_FALSE(loc.setLanguage("fr", &error));
    CHECK_FALSE(loc.setLanguage("es", &error));
    CHECK_FALSE(loc.setLanguage("it", &error));
    CHECK(error.find("not a string") != std::string::npos);
    CHECK_FALSE(loc.setLanguage("nl", &error)); // no table at all
    CHECK(loc.language() == "de");
    CHECK(loc.revision() == revision);
    CHECK(loc.tr("menu.start") == "Starten");
}

TEST_CASE("Loc: substitute replaces tr keys in a document and a change of language bumps the revision") {
    LocFixture f;
    stok::Localization loc(f.vfs);
    REQUIRE(loc.setLanguage("de", nullptr));
    const uint64_t first = loc.revision();
    CHECK(loc.substitute("<div>{{tr:menu.start}}</div><div>{{tr:menu.quit}}</div>{ plain }") == "<div>Starten</div><div>Beenden</div>{ plain }");
    CHECK(loc.substitute("open {{tr:broken") == "open {{tr:broken");
    REQUIRE(loc.setLanguage("en", nullptr));
    CHECK(loc.revision() > first);
    CHECK(loc.substitute("{{tr:menu.start}}") == "Start");
}
