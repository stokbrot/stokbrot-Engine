#include "stok/core/assert.hpp"
#include "stok/core/cvar.hpp"
#include "stok/core/log.hpp"

#include <doctest/doctest.h>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace fs = std::filesystem;
using stok::CVarLayer;
using stok::CVarRegistry;

bool contains(const std::string &text, const std::string &part) {
    return text.find(part) != std::string::npos;
}

// Records assertion failures instead of aborting; silences the console while a test runs.
std::vector<std::string> g_failures;
void recordFailure(const stok::AssertFailure &failure) { g_failures.push_back(failure.message); }

struct FailureCapture {
    stok::AssertHandler previous;
    FailureCapture() {
        g_failures.clear();
        stok::logSetConsoleEnabled(false);
        previous = stok::setAssertHandler(recordFailure);
    }
    ~FailureCapture() {
        stok::setAssertHandler(previous);
        stok::logSetConsoleEnabled(true);
    }
};

fs::path tempFile(const char *name) {
    return fs::temp_directory_path() / "stok_tests" / "cvar" / name;
}

} // namespace

TEST_CASE("CVar: each type registers with its default and reads back") {
    CVarRegistry registry;
    const auto flag = registry.add("test.flag", true, "a bool");
    const auto count = registry.add<int64_t>("test.count", 7, "an int");
    const auto scale = registry.add("test.scale", 1.5, "a float");
    const auto label = registry.add<std::string>("test.label", "hello", "a string");

    REQUIRE(flag.valid());
    CHECK(flag.get() == true);
    CHECK(count.get() == 7);
    CHECK(scale.get() == 1.5);
    CHECK(label.get() == "hello");
    CHECK(flag.name() == "test.flag");
}

TEST_CASE("CVar: info reports description, flags, default and the providing layer") {
    CVarRegistry registry;
    registry.add<int64_t>("test.count", 7, "how many", stok::CVAR_SAVED);

    auto info = registry.info("test.count");
    REQUIRE(info.has_value());
    CHECK(info->description == "how many");
    CHECK(info->type == stok::CVarType::Int);
    CHECK((info->flags & stok::CVAR_SAVED) != 0);
    CHECK(std::get<int64_t>(info->value) == 7);
    CHECK(std::get<int64_t>(info->defaultValue) == 7);
    CHECK_FALSE(info->layer.has_value()); // the code default

    CHECK(registry.setFromString("test.count", "9", CVarLayer::Project, nullptr));
    info = registry.info("test.count");
    CHECK(std::get<int64_t>(info->value) == 9);
    REQUIRE(info->layer.has_value());
    CHECK(*info->layer == CVarLayer::Project);

    CHECK_FALSE(registry.info("test.nope").has_value());
    CHECK(registry.exists("test.count"));
    CHECK_FALSE(registry.exists("test.nope"));
}

TEST_CASE("CVar: layers apply in the order engine < project < user < runtime") {
    CVarRegistry registry;
    const auto count = registry.add<int64_t>("test.count", 0, "");

    // set in "wrong" order on purpose: priority must not depend on when a layer was written
    CHECK(registry.setFromString("test.count", "30", CVarLayer::User, nullptr));
    CHECK(count.get() == 30);
    CHECK(registry.setFromString("test.count", "10", CVarLayer::Engine, nullptr));
    CHECK(count.get() == 30); // user still wins
    CHECK(registry.setFromString("test.count", "20", CVarLayer::Project, nullptr));
    CHECK(count.get() == 30);
    CHECK(registry.setFromString("test.count", "40", CVarLayer::Runtime, nullptr));
    CHECK(count.get() == 40);

    registry.clearLayer(CVarLayer::Runtime);
    CHECK(count.get() == 30);
    registry.clearLayer(CVarLayer::User);
    CHECK(count.get() == 20);
    registry.clearLayer(CVarLayer::Project);
    CHECK(count.get() == 10);
    registry.clearLayer(CVarLayer::Engine);
    CHECK(count.get() == 0); // back to the code default
}

TEST_CASE("CVar: the preset layer is below the engine layer and saveFile treats it as a default") {
    CVarRegistry registry;
    const auto count = registry.add<int64_t>("test.count", 0, "", stok::CVAR_SAVED);

    CHECK(registry.setFromString("test.count", "5", CVarLayer::Preset, nullptr));
    CHECK(count.get() == 5);
    CHECK(*registry.info("test.count")->layer == CVarLayer::Preset);
    CHECK(std::string(stok::cvarLayerName(CVarLayer::Preset)) == "preset");
    CHECK(registry.saveText().find("test.count") == std::string::npos); // a preset value is nothing the user changed

    CHECK(registry.setFromString("test.count", "10", CVarLayer::Engine, nullptr));
    CHECK(count.get() == 10); // every config layer wins over the preset
    registry.clearLayer(CVarLayer::Engine);
    CHECK(count.get() == 5);
    CHECK(registry.setFromString("test.count", "7", CVarLayer::User, nullptr));
    CHECK(registry.saveText().find("test.count = 7") != std::string::npos);
    registry.clearLayer(CVarLayer::User);
    registry.clearLayer(CVarLayer::Preset);
    CHECK(count.get() == 0);
}

TEST_CASE("CVar: layering through config text") {
    CVarRegistry registry;
    const auto vsync = registry.add("r.vsync", true, "");
    const auto name = registry.add<std::string>("player.name", "default", "");

    registry.loadText("r.vsync = false\nplayer.name = engine\n", "engine.cfg", CVarLayer::Engine);
    registry.loadText("player.name = project\n", "project.cfg", CVarLayer::Project);
    registry.loadText("r.vsync = true\n", "user.cfg", CVarLayer::User);

    CHECK(vsync.get() == true);          // user layer beats engine layer
    CHECK(name.get() == "project");      // project beats engine; user did not set it
    CHECK(*registry.info("r.vsync")->layer == CVarLayer::User);
    CHECK(*registry.info("player.name")->layer == CVarLayer::Project);
}

TEST_CASE("CVar: values of the wrong type are rejected with a clear error and change nothing") {
    CVarRegistry registry;
    const auto flag = registry.add("test.flag", true, "");
    const auto count = registry.add<int64_t>("test.count", 5, "");
    const auto scale = registry.add("test.scale", 2.0, "");

    struct Case {
        const char *name;
        const char *text;
        const char *expected;
    };
    const Case cases[] = {
        {"test.flag", "maybe", "expects a bool"},
        {"test.flag", "", "expects a bool"},
        {"test.count", "1.5", "expects an integer"},
        {"test.count", "abc", "expects an integer"},
        {"test.count", "", "expects an integer"},
        {"test.count", "99999999999999999999", "expects an integer"}, // overflow
        {"test.count", "12abc", "expects an integer"},
        {"test.scale", "fast", "expects a number"},
        {"test.scale", "1.5x", "expects a number"},
    };
    for (const auto &c : cases) {
        CAPTURE(c.name);
        CAPTURE(c.text);
        std::string error;
        CHECK_FALSE(registry.setFromString(c.name, c.text, CVarLayer::Runtime, &error));
        CHECK(contains(error, std::string("cvar '") + c.name + "'"));
        CHECK(contains(error, c.expected));
        CHECK(contains(error, std::string("'") + c.text + "'"));
    }
    CHECK(flag.get() == true);
    CHECK(count.get() == 5);
    CHECK(scale.get() == 2.0);
}

TEST_CASE("CVar: accepted spellings") {
    CVarRegistry registry;
    const auto flag = registry.add("test.flag", false, "");
    const auto count = registry.add<int64_t>("test.count", 0, "");
    const auto scale = registry.add("test.scale", 0.0, "");

    for (const char *yes : {"true", "TRUE", "1", "on", "Yes", " true "}) {
        CAPTURE(yes);
        flag.set(false);
        CHECK(registry.setFromString("test.flag", yes, CVarLayer::Runtime, nullptr));
        CHECK(flag.get() == true);
    }
    for (const char *no : {"false", "False", "0", "off", "NO"}) {
        CAPTURE(no);
        flag.set(true);
        CHECK(registry.setFromString("test.flag", no, CVarLayer::Runtime, nullptr));
        CHECK(flag.get() == false);
    }
    CHECK(registry.setFromString("test.count", " -42 ", CVarLayer::Runtime, nullptr));
    CHECK(count.get() == -42);
    CHECK(registry.setFromString("test.scale", "1e3", CVarLayer::Runtime, nullptr));
    CHECK(scale.get() == 1000.0);
    CHECK(registry.setFromString("test.scale", ".5", CVarLayer::Runtime, nullptr));
    CHECK(scale.get() == 0.5);
    CHECK(registry.setFromString("test.scale", "3", CVarLayer::Runtime, nullptr)); // an int is a fine float
    CHECK(scale.get() == 3.0);
}

TEST_CASE("CVar: setValue requires the exact type") {
    CVarRegistry registry;
    const auto flag = registry.add("test.flag", false, "");
    std::string error;
    CHECK_FALSE(registry.setValue("test.flag", stok::CVarValue(int64_t{1}), CVarLayer::Runtime, &error));
    CHECK(contains(error, "is a bool"));
    CHECK(flag.get() == false);
    CHECK(registry.setValue("test.flag", stok::CVarValue(true), CVarLayer::Runtime, &error));
    CHECK(flag.get() == true);
}

TEST_CASE("CVar: unknown names are errors, the error pointer is optional") {
    CVarRegistry registry;
    std::string error;
    CHECK_FALSE(registry.setFromString("no.such", "1", CVarLayer::Runtime, &error));
    CHECK(contains(error, "unknown cvar 'no.such'"));
    CHECK_FALSE(registry.setFromString("no.such", "1", CVarLayer::Runtime, nullptr));
    CHECK_FALSE(registry.setValue("no.such", stok::CVarValue(true), CVarLayer::Runtime, nullptr));
}

TEST_CASE("CVar: read-only cvars accept config layers but not runtime changes") {
    CVarRegistry registry;
    const auto threads = registry.add<int64_t>("test.threads", 4, "", stok::CVAR_READ_ONLY);

    CHECK(registry.setFromString("test.threads", "8", CVarLayer::Project, nullptr));
    CHECK(threads.get() == 8);
    CHECK(registry.setFromString("test.threads", "6", CVarLayer::User, nullptr));
    CHECK(threads.get() == 6);

    std::string error;
    CHECK_FALSE(registry.setFromString("test.threads", "2", CVarLayer::Runtime, &error));
    CHECK(contains(error, "read-only"));
    CHECK_FALSE(threads.set(2, &error));
    CHECK(threads.get() == 6);
}

TEST_CASE("CVar: a validator can reject values") {
    CVarRegistry registry;
    const auto percent = registry.add<int64_t>("test.percent", 50, "", stok::CVAR_NONE,
        [](const stok::CVarValue &value) -> std::string {
            const int64_t v = std::get<int64_t>(value);
            return (v >= 0 && v <= 100) ? std::string() : "must be between 0 and 100, got " + std::to_string(v);
        });
    std::string error;
    CHECK(percent.set(80));
    CHECK_FALSE(percent.set(101, &error));
    CHECK(contains(error, "must be between 0 and 100, got 101"));
    CHECK_FALSE(percent.set(-1));
    CHECK(percent.get() == 80);
    // config layers are validated too
    CHECK_FALSE(registry.setFromString("test.percent", "500", CVarLayer::User, &error));
    CHECK(percent.get() == 80);
}

TEST_CASE("CVar: change callbacks fire only when the effective value changes") {
    CVarRegistry registry;
    const auto count = registry.add<int64_t>("test.count", 1, "");
    std::vector<int64_t> seen;
    count.onChange([&](const int64_t &value) { seen.push_back(value); });

    count.set(2);
    count.set(2); // same value: no callback
    count.set(3);
    CHECK(seen == std::vector<int64_t>{2, 3});

    // a lower layer changing underneath a higher one does not change the effective value
    registry.setFromString("test.count", "50", CVarLayer::Engine, nullptr);
    CHECK(seen.size() == 2);
    CHECK(count.get() == 3);

    // removing the runtime layer exposes the engine layer
    registry.clearLayer(CVarLayer::Runtime);
    CHECK(seen == std::vector<int64_t>{2, 3, 50});
    registry.clearLayer(CVarLayer::Runtime); // nothing left to clear
    CHECK(seen.size() == 3);

    // a rejected change does not call back
    const auto locked = registry.add<int64_t>("test.locked", 1, "", stok::CVAR_READ_ONLY);
    int calls = 0;
    locked.onChange([&](const int64_t &) { ++calls; });
    CHECK_FALSE(locked.set(5));
    CHECK(calls == 0);
}

TEST_CASE("CVar: a callback may read and set other cvars (the registry is not locked)") {
    CVarRegistry registry;
    const auto source = registry.add<int64_t>("test.source", 0, "");
    const auto mirror = registry.add<int64_t>("test.mirror", 0, "");
    source.onChange([&](const int64_t &value) {
        CHECK(registry.exists("test.mirror")); // would deadlock if the lock were still held
        mirror.set(value * 2);
    });
    source.set(21);
    CHECK(mirror.get() == 42);
}

TEST_CASE("CVar: config text accepts comments, blank lines, spacing, quotes and CRLF") {
    CVarRegistry registry;
    const auto flag = registry.add("test.flag", false, "");
    const auto count = registry.add<int64_t>("test.count", 0, "");
    const auto scale = registry.add("test.scale", 0.0, "");
    const auto text = registry.add<std::string>("test.text", "", "");
    const auto quotedFlag = registry.add("test.quoted_flag", false, "");

    const std::string config =
        "\xEF\xBB\xBF# a comment line with a BOM before it\r\n"
        "\r\n"
        "   test.flag   =   true   # trailing comment\r\n"
        "test.count=17\r\n"
        "\ttest.scale = 2.5e2\r\n"
        "test.text = \"hello # not a comment\"  # but this is\r\n"
        "test.quoted_flag = \"yes\"\r\n";
    const auto result = registry.loadText(config, "test.cfg", CVarLayer::User);
    CHECK(result.errors.empty());
    CHECK(result.opened);
    CHECK(result.applied == 5);
    CHECK(flag.get() == true);
    CHECK(count.get() == 17);
    CHECK(scale.get() == 250.0);
    CHECK(text.get() == "hello # not a comment");
    CHECK(quotedFlag.get() == true);
}

TEST_CASE("CVar: string escapes and an unquoted string value") {
    CVarRegistry registry;
    const auto text = registry.add<std::string>("test.text", "", "");

    registry.loadText("test.text = \"a \\\"quoted\\\" word\\tand\\\\slash\\nnewline\"", "x", CVarLayer::User);
    CHECK(text.get() == "a \"quoted\" word\tand\\slash\nnewline");

    registry.loadText("test.text = plain words here", "x", CVarLayer::User);
    CHECK(text.get() == "plain words here");

    registry.loadText("test.text = \"\"", "x", CVarLayer::User); // empty string
    CHECK(text.get() == "");
}

TEST_CASE("CVar: config errors carry file:line and do not stop loading") {
    CVarRegistry registry;
    const auto count = registry.add<int64_t>("test.count", 0, "");
    const auto flag = registry.add("test.flag", false, "");
    const auto text = registry.add<std::string>("test.text", "", "");

    const std::string config =
        "test.count = 1\n"                    // 1 ok
        "no.such.cvar = 5\n"                  // 2 unknown
        "test.count = lots\n"                 // 3 wrong type
        "just some words\n"                   // 4 no '='
        "test.text = \"unterminated\n"        // 5 missing closing quote
        "test.text = \"done\" junk\n"         // 6 text after the closing quote
        "test.text = \"bad \\q escape\"\n"    // 7 bad escape
        "test.flag = true\n";                 // 8 ok
    const auto result = registry.loadText(config, "my.cfg", CVarLayer::User);

    CHECK(result.applied == 2);
    CHECK(count.get() == 1);
    CHECK(flag.get() == true);
    CHECK(text.get() == "");
    REQUIRE(result.errors.size() == 6);
    CHECK(contains(result.errors[0], "my.cfg:2: unknown cvar 'no.such.cvar'"));
    CHECK(contains(result.errors[1], "my.cfg:3: cvar 'test.count': expects an integer, got 'lots'"));
    CHECK(contains(result.errors[2], "my.cfg:4: expected 'name = value'"));
    CHECK(contains(result.errors[3], "my.cfg:5: string is missing its closing quote"));
    CHECK(contains(result.errors[4], "my.cfg:6: unexpected text after the closing quote"));
    CHECK(contains(result.errors[5], "my.cfg:7: unknown escape"));
}

TEST_CASE("CVar: a read-only cvar can be set from a config file") {
    CVarRegistry registry;
    const auto threads = registry.add<int64_t>("test.threads", 4, "", stok::CVAR_READ_ONLY);
    const auto result = registry.loadText("test.threads = 12", "engine.cfg", CVarLayer::Engine);
    CHECK(result.errors.empty());
    CHECK(threads.get() == 12);
}

TEST_CASE("CVar: loadFile reads a file and reports a missing one") {
    CVarRegistry registry;
    const auto count = registry.add<int64_t>("test.count", 0, "");
    const auto path = tempFile("load.cfg");
    fs::create_directories(path.parent_path());
    std::ofstream(path) << "test.count = 99\n";

    auto result = registry.loadFile(path, CVarLayer::Project);
    CHECK(result.opened);
    CHECK(result.errors.empty());
    CHECK(count.get() == 99);

    result = registry.loadFile(tempFile("does_not_exist.cfg"), CVarLayer::Project);
    CHECK_FALSE(result.opened);
    REQUIRE(result.errors.size() == 1);
    CHECK(contains(result.errors[0], "does_not_exist.cfg"));
    CHECK(count.get() == 99);
}

TEST_CASE("CVar: save writes only saved cvars that differ from the layers below user") {
    CVarRegistry registry;
    registry.add("r.vsync", true, "", stok::CVAR_SAVED);
    registry.add<int64_t>("r.shadow_size", 2048, "", stok::CVAR_SAVED);
    registry.add<std::string>("player.name", "Player", "", stok::CVAR_SAVED);
    registry.add("debug.draw", false, "");                    // not saved
    registry.add("r.untouched", 1.0, "", stok::CVAR_SAVED);   // still at its default

    registry.setFromString("r.shadow_size", "1024", CVarLayer::Project, nullptr); // project default
    registry.setFromString("r.vsync", "false", CVarLayer::Runtime, nullptr);      // user changed it
    registry.setFromString("player.name", "Ada \"Bit\"", CVarLayer::Runtime, nullptr);
    registry.setFromString("debug.draw", "true", CVarLayer::Runtime, nullptr);

    const std::string text = registry.saveText();
    CHECK(contains(text, "r.vsync = false\n"));
    CHECK(contains(text, "player.name = \"Ada \\\"Bit\\\"\"\n"));
    CHECK_FALSE(contains(text, "r.shadow_size")); // equals the project value: nothing to remember
    CHECK_FALSE(contains(text, "debug.draw"));    // not a saved cvar
    CHECK_FALSE(contains(text, "r.untouched"));
    CHECK(text.find("player.name") < text.find("r.vsync")); // sorted by name

    // moving r.shadow_size away from the project value writes it
    registry.setFromString("r.shadow_size", "4096", CVarLayer::Runtime, nullptr);
    CHECK(contains(registry.saveText(), "r.shadow_size = 4096\n"));
    // setting it back to the project value removes it again
    registry.setFromString("r.shadow_size", "1024", CVarLayer::Runtime, nullptr);
    CHECK_FALSE(contains(registry.saveText(), "r.shadow_size"));
}

TEST_CASE("CVar: save then load restores the same values, floats exactly") {
    auto build = [](CVarRegistry &registry) {
        registry.add("r.vsync", true, "", stok::CVAR_SAVED);
        registry.add<int64_t>("r.count", 3, "", stok::CVAR_SAVED);
        registry.add("input.sensitivity", 1.0, "", stok::CVAR_SAVED);
        registry.add<std::string>("player.name", "x", "", stok::CVAR_SAVED);
    };
    CVarRegistry first;
    build(first);
    first.setFromString("r.vsync", "off", CVarLayer::Runtime, nullptr);
    first.setFromString("r.count", "-8", CVarLayer::Runtime, nullptr);
    first.setFromString("input.sensitivity", "0.1", CVarLayer::Runtime, nullptr);
    first.setFromString("player.name", "line1\nline2 # \"q\" \\", CVarLayer::Runtime, nullptr);

    const auto path = tempFile("roundtrip/user.cfg");
    fs::remove_all(path.parent_path());
    std::string error;
    REQUIRE_MESSAGE(first.saveFile(path, &error), error); // creates the missing folder
    CHECK_FALSE(fs::exists(path.string() + ".tmp"));

    CVarRegistry second;
    build(second);
    const auto result = second.loadFile(path, CVarLayer::User);
    CHECK(result.errors.empty());
    CHECK(result.applied == 4);
    for (const auto &info : first.list()) {
        CAPTURE(info.name);
        CHECK(second.info(info.name)->value == info.value);
    }
    CHECK(std::get<double>(second.info("input.sensitivity")->value) == 0.1);
}

TEST_CASE("CVar: saveFile reports a path it cannot write") {
    CVarRegistry registry;
    const auto blocker = tempFile("blocked/file.txt");
    fs::create_directories(blocker.parent_path());
    std::ofstream(blocker) << "x";
    std::string error;
    CHECK_FALSE(registry.saveFile(blocker / "user.cfg", &error));
    CHECK_FALSE(error.empty());
    CHECK_FALSE(registry.saveFile(blocker / "user.cfg", nullptr));
}

TEST_CASE("CVar: invalid names are programmer errors and give an invalid handle") {
    FailureCapture capture;
    CVarRegistry registry;
    for (const char *name : {"", "R.vsync", "r..vsync", ".r", "r.", "1r", "r vsync", "r-vsync", "r.2d", "r.vSync"}) {
        CAPTURE(name);
        g_failures.clear();
        const auto handle = registry.add(name, true, "");
        CHECK_FALSE(handle.valid());
        CHECK(g_failures.size() == 1);
        CHECK_FALSE(registry.exists(name));
    }
    for (const char *name : {"a", "r.vsync", "input.mouse_sensitivity", "a1.b2_c", "a.b.c.d"}) {
        CAPTURE(name);
        g_failures.clear();
        CHECK(registry.add(name, true, "").valid());
        CHECK(g_failures.empty());
    }
}

TEST_CASE("CVar: registering a name twice is reported, and the same type returns the existing cvar") {
    FailureCapture capture;
    CVarRegistry registry;
    const auto first = registry.add<int64_t>("test.count", 1, "");
    first.set(5);

    const auto again = registry.add<int64_t>("test.count", 99, "");
    CHECK(g_failures.size() == 1);
    CHECK(contains(g_failures[0], "registered twice"));
    REQUIRE(again.valid());
    CHECK(again.get() == 5); // the original, with its current value

    g_failures.clear();
    const auto wrongType = registry.add("test.count", true, "");
    CHECK(g_failures.size() == 1);
    CHECK_FALSE(wrongType.valid());
}

TEST_CASE("CVar: list is sorted by name") {
    CVarRegistry registry;
    registry.add("z.last", true, "");
    registry.add("a.first", true, "");
    registry.add("m.middle", true, "");
    const auto all = registry.list();
    REQUIRE(all.size() == 3);
    CHECK(all[0].name == "a.first");
    CHECK(all[1].name == "m.middle");
    CHECK(all[2].name == "z.last");
}

TEST_CASE("CVar: reading while another thread writes is safe and never tears a value") {
    CVarRegistry registry;
    const auto count = registry.add<int64_t>("test.count", 0, "");
    const auto text = registry.add<std::string>("test.text", "aaaa", "");
    std::atomic<bool> stop{false};
    std::atomic<int64_t> bad{0};

    std::vector<std::thread> readers;
    for (int i = 0; i < 4; ++i) {
        readers.emplace_back([&] {
            while (!stop) {
                const int64_t value = count.get();
                if (value < 0 || value > 100000) {
                    ++bad;
                }
                const std::string s = text.get();
                if (s != "aaaa" && s != "bbbbbbbb") { // a torn string would show up here
                    ++bad;
                }
            }
        });
    }
    for (int i = 1; i <= 2000; ++i) {
        count.set(i * 50);
        text.set(i % 2 ? "bbbbbbbb" : "aaaa");
    }
    stop = true;
    for (auto &thread : readers) {
        thread.join();
    }
    CHECK(bad == 0);
    CHECK(count.get() == 100000);
}

TEST_CASE("CVar: the core cvars apply log.level to every log category") {
    CVarRegistry registry;
    stok::registerCoreCVars(registry);
    stok::registerCoreCVars(registry); // calling it twice is fine
    REQUIRE(registry.exists("log.level"));
    CHECK(std::get<std::string>(registry.info("log.level")->value) == "info");
    CHECK((registry.info("log.level")->flags & stok::CVAR_SAVED) != 0);

    CHECK(registry.setFromString("log.level", "debug", CVarLayer::Runtime, nullptr));
    CHECK(stokLogCategoryCore.level() == stok::LogLevel::Debug);
    CHECK(stokLogCategoryAssert.level() == stok::LogLevel::Debug);

    std::string error;
    CHECK_FALSE(registry.setFromString("log.level", "loud", CVarLayer::Runtime, &error));
    CHECK(contains(error, "expects trace, debug, info, warn, error, critical or off, got 'loud'"));
    CHECK(stokLogCategoryCore.level() == stok::LogLevel::Debug); // unchanged

    CHECK(registry.setFromString("log.level", "WARN", CVarLayer::Runtime, nullptr));
    CHECK(stokLogCategoryCore.level() == stok::LogLevel::Warn);

    registry.clearLayer(CVarLayer::Runtime); // back to the default "info"
    CHECK(stokLogCategoryCore.level() == stok::LogLevel::Info);
}
