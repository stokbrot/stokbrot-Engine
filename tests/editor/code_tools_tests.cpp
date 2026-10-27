#include "code_tools.hpp"

#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <sstream>

using namespace stok::editor;
namespace fs = std::filesystem;

namespace {

fs::path scratchFolder(const char *name) {
    const fs::path folder = fs::temp_directory_path() / "stok_code_tools_tests" / name;
    fs::remove_all(folder);
    fs::create_directories(folder);
    return folder;
}

std::string readAll(const fs::path &file) {
    std::ifstream in(file, std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    return text.str();
}

bool contains(const std::string &text, const std::string &part) {
    return text.find(part) != std::string::npos;
}

} // namespace

TEST_CASE("validateCodeName accepts identifiers and names the problem otherwise") {
    CHECK(validateCodeName("Door").empty());
    CHECK(validateCodeName("open_speed2").empty());
    CHECK_FALSE(validateCodeName("").empty());
    CHECK_FALSE(validateCodeName("2fast").empty());
    CHECK_FALSE(validateCodeName("my door").empty());
    CHECK_FALSE(validateCodeName("class").empty());
}

TEST_CASE("validateComponent refuses duplicate and invalid field names") {
    CHECK(validateComponent("Door", {{"speed", FieldKind::Float}, {"open", FieldKind::Bool}}).empty());
    CHECK(contains(validateComponent("Door", {{"speed", FieldKind::Float}, {"speed", FieldKind::Int}}), "twice"));
    CHECK_FALSE(validateComponent("Door", {{"1x", FieldKind::Float}}).empty());
    CHECK_FALSE(validateComponent("", {}).empty());
}

TEST_CASE("generateComponentSource writes struct registration system and part") {
    const std::string text = generateComponentSource(
        "mygame", "Door", {{"speed", FieldKind::Float}, {"open", FieldKind::Bool}, {"offset", FieldKind::Vec3}, {"label", FieldKind::String}});
    CHECK(contains(text, "struct Door {"));
    CHECK(contains(text, "float speed = 0.0f;"));
    CHECK(contains(text, "glm::vec3 offset = {0.0f, 0.0f, 0.0f};"));
    CHECK(contains(text, "std::string label = {};"));
    CHECK(contains(text, "#include \"stok/game.hpp\""));
    CHECK(contains(text, "void update(game::Entity self, float dt)"));
    CHECK(contains(text, "your code here"));
    CHECK(contains(text, "STOK_COMPONENT(Door, speed, open, offset, label)"));
    CHECK(contains(generateComponentSource("mygame", "Tag", {}), "STOK_COMPONENT(Tag)"));
}

TEST_CASE("writeComponentFile writes src name cpp and refuses an existing file") {
    const fs::path code = scratchFolder("write");
    fs::path written;
    std::string error;
    REQUIRE(writeComponentFile(code, "mygame", "DoorOpener", {{"speed", FieldKind::Float}}, &written, &error));
    CHECK(written.filename() == "door_opener.cpp");
    CHECK(contains(readAll(written), "struct DoorOpener"));
    CHECK_FALSE(writeComponentFile(code, "mygame", "DoorOpener", {}, &written, &error));
    CHECK(contains(error, "exists"));
    CHECK_FALSE(writeComponentFile(code, "mygame", "bad name", {}, &written, &error));
}

TEST_CASE("parseDiagnostic reads MSVC and GNU compiler lines") {
    const auto msvc = parseDiagnostic("C:\\games\\Room\\code\\src\\door.cpp(12): error C2065: 'x': undeclared identifier");
    REQUIRE(msvc);
    CHECK(msvc->file == "C:\\games\\Room\\code\\src\\door.cpp");
    CHECK(msvc->line == 12);
    CHECK(msvc->error);
    const auto withColumn = parseDiagnostic("door.cpp(7,3): warning C4100: unused");
    REQUIRE(withColumn);
    CHECK(withColumn->line == 7);
    CHECK_FALSE(withColumn->error);
    const auto gnu = parseDiagnostic("/home/x/door.cpp:30:5: error: expected ';'");
    REQUIRE(gnu);
    CHECK(gnu->file == "/home/x/door.cpp");
    CHECK(gnu->line == 30);
    const auto drive = parseDiagnostic("C:\\x\\door.cpp:30:5: error: expected ';'");
    REQUIRE(drive);
    CHECK(drive->file == "C:\\x\\door.cpp");
    CHECK_FALSE(parseDiagnostic("[1/3] Building CXX object door.obj"));
}

TEST_CASE("isCompilerMessage also flags linker errors without a line") {
    bool isError = false;
    CHECK(isCompilerMessage("LINK : fatal error LNK1104: cannot open file", &isError));
    CHECK(isError);
    CHECK(isCompilerMessage("door.cpp(1): warning C4100: x", &isError));
    CHECK_FALSE(isError);
    CHECK_FALSE(isCompilerMessage("-- Configuring done", &isError));
}

TEST_CASE("writeBuildScript builds a cmd with configure and build steps") {
    const fs::path folder = scratchFolder("script");
    const fs::path script = folder / "build" / "stok_build.cmd";
    std::string error;
    REQUIRE(writeBuildScript(script, "C:\\VS\\vcvars64.bat", folder / "code", "C:\\sdk", &error));
    const std::string text = readAll(script);
    CHECK(contains(text, "call \"C:\\VS\\vcvars64.bat\""));
    CHECK(contains(text, "-DCMAKE_PREFIX_PATH=C:/sdk"));
    CHECK(contains(text, "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON")); // VS Code completes from code/build/compile_commands.json
    CHECK(contains(text, "cmake --build build"));
}

TEST_CASE("findSdkRoot needs the cmake package next to the editor") {
    const fs::path root = scratchFolder("sdk");
    fs::create_directories(root / "bin");
    CHECK(findSdkRoot(root / "bin").empty());
    fs::create_directories(root / "lib" / "cmake" / "Stokbrot");
    std::ofstream(root / "lib" / "cmake" / "Stokbrot" / "StokbrotConfig.cmake") << "#";
    CHECK(findSdkRoot(root / "bin") == root);
}
