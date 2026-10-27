#include "project_templates.hpp"

#include "code_tools.hpp"

#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <sstream>

using namespace stok::editor;
namespace fs = std::filesystem;

namespace {

fs::path scratch(const char *name) {
    const fs::path folder = fs::temp_directory_path() / "stok_project_templates_tests" / name;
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

} // namespace

TEST_CASE("old template ids map to default and identifiers are valid C++ names") {
    CHECK(canonicalTemplateId("empty") == "default");
    CHECK(canonicalTemplateId("game_code") == "default");
    CHECK(canonicalTemplateId("default") == "default");
    CHECK(canonicalTemplateId("nope") == "nope");
    CHECK(projectIdentifier("My Game") == "My_Game");
    CHECK(projectIdentifier("3d-run") == "_3d_run");
}

TEST_CASE("a new project always has the code scaffold and a game module") {
    const std::vector<TemplateInfo> templates = listTemplates(STOK_TEST_TEMPLATES_DIR);
    REQUIRE(templates.size() == 1);
    REQUIRE(templates[0].id == "default");
    const fs::path parent = scratch("create");
    const CreateProjectResult created = createProjectFromTemplate(templates[0], parent, "My Game");
    REQUIRE(created.projectFile.has_value());
    const fs::path root = parent / "My Game";
    CHECK(readAll(*created.projectFile).find("\"gameModule\": \"My_Game\"") != std::string::npos);
    CHECK(fs::exists(root / "code" / "CMakeLists.txt"));
    CHECK(fs::exists(root / "code" / "src" / "module.cpp"));
    CHECK(readAll(root / "code" / "CMakeLists.txt").find("project(My_Game") != std::string::npos);
    CHECK_FALSE(hasComponentSources(root)); // only module.cpp: nothing to build yet
}

TEST_CASE("addCodeScaffold gives an older project its code and keeps existing files") {
    const fs::path root = scratch("old") / "Old";
    fs::create_directories(root);
    std::string module;
    std::string error;
    REQUIRE(addCodeScaffold(STOK_TEST_TEMPLATES_DIR, root, "Old Project", &module, &error));
    CHECK(module == "Old_Project");
    CHECK(fs::exists(root / "code" / "CMakeLists.txt"));
    std::ofstream(root / "code" / "src" / "module.cpp") << "// mine";
    REQUIRE(addCodeScaffold(STOK_TEST_TEMPLATES_DIR, root, "Old Project", &module, &error));
    CHECK(readAll(root / "code" / "src" / "module.cpp") == "// mine");
    CHECK_FALSE(addCodeScaffold(scratch("none"), scratch("old2"), "X", &module, &error));
    CHECK_FALSE(error.empty());
}
