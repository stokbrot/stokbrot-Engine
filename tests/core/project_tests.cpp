#include "stok/core/project.hpp"
#include "stok/core/version.hpp"

#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <string>

namespace {

namespace fs = std::filesystem;

// A fresh, empty temp folder per test case.
struct TempFolder {
    fs::path path;
    explicit TempFolder(const std::string &name)
        : path(fs::temp_directory_path() / "stok_tests" / "project" / name) {
        fs::remove_all(path);
        fs::create_directories(path);
    }
    fs::path write(const std::string &fileName, const std::string &content) const {
        std::ofstream(path / fileName, std::ios::binary) << content;
        return path / fileName;
    }
};

const char *VALID = R"({
  "name": "Test Project",
  "engineVersion": "0.2.0",
  "startScene": "scenes/main.scene",
  "settings": { "fixedTickRate": 60, "gravity": 9.81, "vsync": true, "layers": "config/layers.json" }
})";

// VALID with one field replaced
std::string withField(const std::string &key, const std::string &jsonValue) {
    return "{ \"name\": \"P\", \"engineVersion\": \"0.2.0\", \"startScene\": \"s.scene\", \"" + key +
           "\": " + jsonValue + " }";
}

bool contains(const std::string &text, const std::string &part) {
    return text.find(part) != std::string::npos;
}

} // namespace

TEST_CASE("Project: loads a valid .stokproj file") {
    TempFolder folder("valid_file");
    const auto file = folder.write("test.stokproj", VALID);

    const auto result = stok::Project::load(file);
    REQUIRE_MESSAGE(result.project.has_value(), result.error);
    CHECK(result.error.empty());
    const auto &project = *result.project;
    CHECK(project.name() == "Test Project");
    CHECK(project.engineVersion() == "0.2.0");
    CHECK(project.startScene() == "scenes/main.scene");
    CHECK(project.rootDirectory() == fs::absolute(folder.path).lexically_normal());
    CHECK(project.projectFile().filename() == "test.stokproj");
}

TEST_CASE("Project: settings keep their types") {
    TempFolder folder("settings");
    const auto result = stok::Project::load(folder.write("p.stokproj", VALID));
    REQUIRE(result.project.has_value());
    const auto &project = *result.project;
    CHECK(std::get<int64_t>(*project.setting("fixedTickRate")) == 60);
    CHECK(std::get<double>(*project.setting("gravity")) == doctest::Approx(9.81));
    CHECK(std::get<bool>(*project.setting("vsync")) == true);
    CHECK(std::get<std::string>(*project.setting("layers")) == "config/layers.json");
    CHECK_FALSE(project.setting("missing").has_value());
}

TEST_CASE("Project: settings are optional, nested values are rejected") {
    TempFolder folder("settings_optional");
    const auto without = stok::Project::load(folder.write(
        "a.stokproj", R"({"name":"P","engineVersion":"0.2.0","startScene":"s.scene"})"));
    CHECK(without.project.has_value());

    const auto nested = stok::Project::load(folder.write("b.stokproj", withField("settings", R"({"a": {"b": 1}})")));
    CHECK_FALSE(nested.project.has_value());
    CHECK(contains(nested.error, "setting \"a\""));

    const auto notObject = stok::Project::load(folder.write("c.stokproj", withField("settings", "[1]")));
    CHECK_FALSE(notObject.project.has_value());
    CHECK(contains(notObject.error, "\"settings\" must be an object"));
}

TEST_CASE("Project: a folder with exactly one project file loads") {
    TempFolder folder("one_in_folder");
    folder.write("game.stokproj", VALID);
    folder.write("readme.txt", "not a project");

    const auto result = stok::Project::load(folder.path);
    REQUIRE_MESSAGE(result.project.has_value(), result.error);
    CHECK(result.project->projectFile().filename() == "game.stokproj");
}

TEST_CASE("Project: an empty folder, two project files, or a bad path fail with a clear error") {
    TempFolder folder("folder_errors");
    auto result = stok::Project::load(folder.path);
    CHECK_FALSE(result.project.has_value());
    CHECK(contains(result.error, "no .stokproj file"));
    CHECK(contains(result.error, "folder_errors"));

    folder.write("a.stokproj", VALID);
    folder.write("b.stokproj", VALID);
    result = stok::Project::load(folder.path);
    CHECK_FALSE(result.project.has_value());
    CHECK(contains(result.error, "more than one"));
    CHECK(contains(result.error, "a.stokproj"));
    CHECK(contains(result.error, "b.stokproj"));

    result = stok::Project::load(folder.path / "nope.stokproj");
    CHECK_FALSE(result.project.has_value());
    CHECK(contains(result.error, "no such file"));

    result = stok::Project::load(folder.write("project.json", VALID));
    CHECK_FALSE(result.project.has_value());
    CHECK(contains(result.error, "not a .stokproj file"));
}

TEST_CASE("Project: invalid JSON reports the file and the position") {
    TempFolder folder("invalid_json");
    const auto file = folder.write("bad.stokproj", "{\n  \"name\": \"P\",\n  \"engineVersion\" 0.1.0\n}");
    const auto result = stok::Project::load(file);
    CHECK_FALSE(result.project.has_value());
    CHECK(contains(result.error, "bad.stokproj"));
    CHECK(contains(result.error, "invalid JSON"));
    CHECK(contains(result.error, "line 3")); // nlohmann reports line and column

    const auto notObject = stok::Project::load(folder.write("array.stokproj", "[1, 2]"));
    CHECK_FALSE(notObject.project.has_value());
    CHECK(contains(notObject.error, "JSON object"));

    const auto empty = stok::Project::load(folder.write("empty.stokproj", ""));
    CHECK_FALSE(empty.project.has_value());
    CHECK(contains(empty.error, "invalid JSON"));
}

TEST_CASE("Project: missing or mistyped required fields name the field") {
    TempFolder folder("fields");
    struct Case {
        const char *json;
        const char *expectedInError;
    };
    const Case cases[] = {
        {R"({"engineVersion":"0.2.0","startScene":"s.scene"})", "missing required field \"name\""},
        {R"({"name":"P","startScene":"s.scene"})", "missing required field \"engineVersion\""},
        {R"({"name":"P","engineVersion":"0.2.0"})", "missing required field \"startScene\""},
        {R"({"name":5,"engineVersion":"0.2.0","startScene":"s.scene"})", "\"name\" must be a non-empty string"},
        {R"({"name":"","engineVersion":"0.2.0","startScene":"s.scene"})", "\"name\" must be a non-empty string"},
        {R"({"name":"P","engineVersion":1,"startScene":"s.scene"})", "\"engineVersion\" must be a non-empty string"},
        {R"({"name":"P","engineVersion":"0.2.0","startScene":["a"]})", "\"startScene\" must be a non-empty string"},
    };
    for (const auto &c : cases) {
        CAPTURE(c.json);
        const auto result = stok::Project::load(folder.write("p.stokproj", c.json));
        CHECK_FALSE(result.project.has_value());
        CHECK(contains(result.error, c.expectedInError));
        CHECK(contains(result.error, "p.stokproj"));
    }
}

TEST_CASE("Project: malformed engineVersion strings are rejected") {
    TempFolder folder("bad_version");
    for (const char *version : {"", "0.1", "0.1.0.0", "a.b.c", "0.1.x", "-1.0.0", "0..1", "v0.1.0", "0.1.0 "}) {
        CAPTURE(version);
        const auto result = stok::Project::load(folder.write(
            "p.stokproj", std::string(R"({"name":"P","startScene":"s.scene","engineVersion":")") + version + "\"}"));
        CHECK_FALSE(result.project.has_value());
    }
    const auto result = stok::Project::load(
        folder.write("q.stokproj", R"({"name":"P","startScene":"s.scene","engineVersion":"0.1"})"));
    CHECK(contains(result.error, "must look like"));
}

TEST_CASE("Project: version compatibility while the engine is 0.x") {
    // this test documents the rule for engine 0.2.x; revisit it when the engine version changes
    REQUIRE(std::string(stok::engineVersion()).rfind("0.2.", 0) == 0);
    TempFolder folder("compat");
    auto load = [&](const char *version) {
        return stok::Project::load(folder.write(
            "p.stokproj", std::string(R"({"name":"P","startScene":"s.scene","engineVersion":")") + version + "\"}"));
    };

    CHECK(load("0.2.0").project.has_value());
    CHECK(load("0.2.7").project.has_value()); // patch differences are accepted
    CHECK(load("0.2.99").project.has_value());

    const auto newer = load("0.3.0"); // different minor: rejected
    CHECK_FALSE(newer.project.has_value());
    CHECK(contains(newer.error, "was made for engine 0.3.0"));
    CHECK_FALSE(load("0.1.0").project.has_value());
    CHECK(contains(newer.error, std::string("this is engine ") + stok::engineVersion()));

    CHECK_FALSE(load("0.0.9").project.has_value());
    CHECK_FALSE(load("1.0.0").project.has_value());
    CHECK_FALSE(load("1.1.0").project.has_value());
}

TEST_CASE("Project: startScene must stay inside the project") {
    TempFolder folder("start_scene");
    // JSON text of the startScene value; the last one is the Windows path C:\abs.scene
    for (const char *scene : {R"("../outside.scene")", R"("a/../../outside.scene")", R"("/abs.scene")",
                              R"("C:/abs.scene")", R"("C:\\abs.scene")"}) {
        CAPTURE(scene);
        const auto result = stok::Project::load(folder.write(
            "p.stokproj", std::string(R"({"name":"P","engineVersion":"0.2.0","startScene":)") + scene + "}"));
        CHECK_FALSE(result.project.has_value());
        CHECK(contains(result.error, "\"startScene\" must be a relative path inside the project"));
    }
    const auto ok = stok::Project::load(folder.write(
        "q.stokproj", R"({"name":"P","engineVersion":"0.2.0","startScene":"a/../scenes/main.scene"})"));
    CHECK(ok.project.has_value()); // normalizes to scenes/main.scene, still inside
}

TEST_CASE("Project: resolve() stays inside the project folder") {
    TempFolder folder("resolve");
    const auto result = stok::Project::load(folder.write("p.stokproj", VALID));
    REQUIRE(result.project.has_value());
    const auto &project = *result.project;
    const fs::path root = fs::absolute(folder.path).lexically_normal();

    CHECK(project.resolve("scenes/main.scene") == (root / "scenes" / "main.scene"));
    CHECK(project.resolve("a/b/../c.txt") == (root / "a" / "c.txt"));
    CHECK(project.resolve("./x.txt") == (root / "x.txt"));
    CHECK(project.resolve(".") == root);
    CHECK(project.resolve("scenes/") == (root / "scenes")); // no trailing separator
    CHECK(project.resolve("a\\b.txt") == (root / "a" / "b.txt")); // backslashes work on Windows

    CHECK_FALSE(project.resolve("../outside.txt").has_value());
    CHECK_FALSE(project.resolve("a/../../outside.txt").has_value());
    CHECK_FALSE(project.resolve("..").has_value());
    CHECK_FALSE(project.resolve("").has_value());
    CHECK_FALSE(project.resolve("/etc/passwd").has_value());
    CHECK_FALSE(project.resolve("C:/Windows/notepad.exe").has_value());
    CHECK_FALSE(project.resolve("\\\\server\\share\\x").has_value());
    // a sibling folder that merely starts with the same name is not inside
    CHECK_FALSE(project.resolve("../" + folder.path.filename().string() + "_other/x").has_value());
}

TEST_CASE("Project: saving keeps the other fields and round-trips edited settings and start scene") {
    TempFolder folder("save");
    const fs::path file = folder.write("p.stokproj", R"({"name":"P","engineVersion":"0.2.0","startScene":"a.scene","extra":{"keep":1},"settings":{"vsync":true,"old":3}})");
    auto loaded = stok::Project::load(file);
    REQUIRE(loaded.project);
    stok::Project &project = *loaded.project;
    std::string error;
    CHECK_FALSE(project.setStartScene("../outside.scene", &error));
    CHECK(project.setStartScene("scenes/b.scene", &error));
    project.setSetting("fixedTickRate", int64_t{30});
    project.setSetting("gravity", 9.5);
    project.setSetting("title", std::string("Hi"));
    CHECK(project.removeSetting("old"));
    CHECK(project.save(&error));

    auto again = stok::Project::load(file);
    REQUIRE(again.project);
    CHECK(again.project->startScene() == "scenes/b.scene");
    CHECK(std::get<int64_t>(*again.project->setting("fixedTickRate")) == 30);
    CHECK(std::get<double>(*again.project->setting("gravity")) == 9.5);
    CHECK(std::get<std::string>(*again.project->setting("title")) == "Hi");
    CHECK(std::get<bool>(*again.project->setting("vsync")));
    CHECK_FALSE(again.project->setting("old"));
    std::ifstream stream(file);
    const std::string text((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
    CHECK(text.find("\"extra\"") != std::string::npos);
}
