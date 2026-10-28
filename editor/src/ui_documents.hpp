#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace stok::editor {

// UI documents without hand work (decision 120): the Assets panel's Create > UI Document writes ui/<name>.rml and ui/<name>.rcss from
// <templates>/ui/<kind>.rml|.rcss ({{name}} replaced) so nobody makes folders or copies files by hand.
enum class UiKind { Empty, MainMenu, Hud };

const char *uiKindName(UiKind kind);     // "Empty", "Main Menu", "HUD"
const char *uiKindTemplate(UiKind kind); // the file stem under templates/ui: "empty", "main_menu", "hud"

// A document name is also a file name and an RmlUi document name: letters, digits, '_' and '-', 1..48 characters, starting with a letter.
bool isValidUiName(std::string_view name, std::string *why);

// Writes <projectRoot>/ui/<name>.rml and .rcss (the folder is made if needed). Refuses an existing document. `rml` receives the .rml path.
bool createUiDocument(const std::filesystem::path &templatesRoot, const std::filesystem::path &projectRoot, std::string_view name, UiKind kind,
                      std::filesystem::path *rml, std::string *error);

// The names (file stems) of <projectRoot>/ui/*.rml, sorted.
std::vector<std::string> listUiDocuments(const std::filesystem::path &projectRoot);

} // namespace stok::editor
