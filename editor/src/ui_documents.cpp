#include "ui_documents.hpp"

#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <optional>
#include <sstream>

STOK_DECLARE_LOG_CATEGORY(Editor)

namespace stok::editor {

namespace fs = std::filesystem;

namespace {

std::optional<std::string> readText(const fs::path &path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return std::nullopt;
    }
    std::ostringstream text;
    text << file.rdbuf();
    return text.str();
}

} // namespace

const char *uiKindName(UiKind kind) {
    switch (kind) {
    case UiKind::Empty: return "Empty";
    case UiKind::MainMenu: return "Main Menu";
    case UiKind::Hud: return "HUD";
    }
    return "";
}

const char *uiKindTemplate(UiKind kind) {
    switch (kind) {
    case UiKind::Empty: return "empty";
    case UiKind::MainMenu: return "main_menu";
    case UiKind::Hud: return "hud";
    }
    return "empty";
}

bool isValidUiName(std::string_view name, std::string *why) {
    const auto fail = [&](const char *message) {
        if (why != nullptr) {
            *why = message;
        }
        return false;
    };
    if (name.empty() || name.size() > 48) {
        return fail("The name needs 1 to 48 characters.");
    }
    if (!std::isalpha(static_cast<unsigned char>(name.front()))) {
        return fail("The name must start with a letter.");
    }
    for (const char c : name) {
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-') {
            return fail("Use only letters, digits, '_' and '-'.");
        }
    }
    return true;
}

bool createUiDocument(const fs::path &templatesRoot, const fs::path &projectRoot, std::string_view name, UiKind kind, fs::path *rml, std::string *error) {
    STOK_PROFILE_ZONE("ui document create");
    const auto fail = [&](std::string message) {
        if (error != nullptr) {
            *error = std::move(message);
        }
        return false;
    };
    std::string why;
    if (!isValidUiName(name, &why)) {
        return fail(why);
    }
    const fs::path folder = projectRoot / "ui";
    const fs::path rmlFile = folder / (std::string(name) + ".rml");
    const fs::path rcssFile = folder / (std::string(name) + ".rcss");
    std::error_code ec;
    if (fs::exists(rmlFile, ec) || fs::exists(rcssFile, ec)) {
        return fail("ui/" + std::string(name) + ".rml or .rcss exists already.");
    }
    const std::string stem = uiKindTemplate(kind);
    std::string texts[2];
    const char *extensions[2] = {".rml", ".rcss"};
    for (int i = 0; i < 2; ++i) {
        const std::optional<std::string> text = readText(templatesRoot / "ui" / (stem + extensions[i]));
        if (!text) {
            return fail("The template templates/ui/" + stem + extensions[i] + " is missing.");
        }
        texts[i] = *text;
        for (size_t at = texts[i].find("{{name}}"); at != std::string::npos; at = texts[i].find("{{name}}", at + name.size())) {
            texts[i].replace(at, 8, name);
        }
    }
    fs::create_directories(folder, ec);
    const fs::path files[2] = {rmlFile, rcssFile};
    for (int i = 0; i < 2; ++i) {
        std::ofstream out(files[i], std::ios::binary);
        if (!out || !(out << texts[i])) {
            return fail("cannot write '" + files[i].string() + "'");
        }
    }
    STOK_LOG_INFO(Editor, "created ui document {} ({})", rmlFile.string(), uiKindName(kind));
    if (rml != nullptr) {
        *rml = rmlFile;
    }
    return true;
}

std::vector<std::string> listUiDocuments(const fs::path &projectRoot) {
    std::vector<std::string> names;
    std::error_code ec;
    for (const fs::directory_entry &entry : fs::directory_iterator(projectRoot / "ui", ec)) {
        if (entry.is_regular_file(ec) && entry.path().extension() == ".rml") {
            names.push_back(entry.path().stem().string());
        }
    }
    std::sort(names.begin(), names.end());
    return names;
}

} // namespace stok::editor
