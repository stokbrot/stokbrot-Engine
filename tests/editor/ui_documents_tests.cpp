#include "ui_documents.hpp"

#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <sstream>

using namespace stok::editor;
namespace fs = std::filesystem;

namespace {

fs::path scratch(const char *name) {
    const fs::path folder = fs::temp_directory_path() / "stok_ui_documents_tests" / name;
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

TEST_CASE("UI document names are file safe") {
    std::string why;
    CHECK(isValidUiName("main_menu", &why));
    CHECK(isValidUiName("Hud-2", &why));
    CHECK_FALSE(isValidUiName("", &why));
    CHECK_FALSE(isValidUiName("2fast", &why));
    CHECK_FALSE(isValidUiName("a/b", &why));
    CHECK_FALSE(isValidUiName("has space", &why));
    CHECK_FALSE(why.empty());
}

TEST_CASE("Creating a UI document writes the rml and rcss from the template and refuses to overwrite") {
    const fs::path project = scratch("create");
    const fs::path templates = STOK_TEST_TEMPLATES_DIR;
    for (const UiKind kind : {UiKind::Empty, UiKind::MainMenu, UiKind::Hud}) {
        const std::string name = std::string("doc_") + uiKindTemplate(kind);
        fs::path rml;
        std::string error;
        REQUIRE_MESSAGE(createUiDocument(templates, project, name, kind, &rml, &error), error);
        CHECK(rml == project / "ui" / (name + ".rml"));
        const std::string text = readAll(rml);
        CHECK(text.find("{{name}}") == std::string::npos);
        CHECK(text.find(name + ".rcss") != std::string::npos);
        CHECK(fs::exists(project / "ui" / (name + ".rcss")));
    }
    CHECK(readAll(project / "ui" / "doc_main_menu.rml").find("data-event=\"start\"") != std::string::npos);
    std::string error;
    CHECK_FALSE(createUiDocument(templates, project, "doc_hud", UiKind::Hud, nullptr, &error));
    CHECK_FALSE(error.empty());
    CHECK_FALSE(createUiDocument(templates, project, "bad name", UiKind::Empty, nullptr, &error));
    const std::vector<std::string> names = listUiDocuments(project);
    REQUIRE(names.size() == 3);
    CHECK(names[0] == "doc_empty");
    CHECK(listUiDocuments(scratch("none")).empty());
}
