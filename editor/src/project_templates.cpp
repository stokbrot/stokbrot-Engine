#include "project_templates.hpp"

#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/version.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <fstream>
#include <sstream>

STOK_DECLARE_LOG_CATEGORY(Editor)

namespace stok::editor {

namespace fs = std::filesystem;

namespace {

std::optional<std::string> readAll(const fs::path &path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return std::nullopt;
    }
    std::ostringstream text;
    text << file.rdbuf();
    return text.str();
}

bool writeAll(const fs::path &path, const std::string &data) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(data.data(), static_cast<std::streamsize>(data.size()));
    return static_cast<bool>(file);
}

std::string trim(std::string_view text) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) {
        text.remove_prefix(1);
    }
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) {
        text.remove_suffix(1);
    }
    return std::string(text);
}

void replaceAll(std::string &text, std::string_view from, std::string_view to) {
    for (size_t at = text.find(from); at != std::string::npos; at = text.find(from, at + to.size())) {
        text.replace(at, from.size(), to);
    }
}

bool isTextFile(const fs::path &path) {
    static constexpr std::array<std::string_view, 9> EXTENSIONS = {".stokproj", ".scene", ".cfg", ".md", ".txt", ".json", ".cpp", ".hpp", ".cmake"};
    return std::find(EXTENSIONS.begin(), EXTENSIONS.end(), path.extension().string()) != EXTENSIONS.end();
}

} // namespace

std::vector<TemplateInfo> listTemplates(const fs::path &root) {
    std::vector<TemplateInfo> found;
    std::error_code error;
    for (const fs::directory_entry &entry : fs::directory_iterator(root, error)) {
        if (!entry.is_directory()) {
            continue;
        }
        const std::optional<std::string> config = readAll(entry.path() / "template.cfg");
        if (!config) {
            continue;
        }
        TemplateInfo info{.id = entry.path().filename().string(), .name = entry.path().filename().string(), .folder = entry.path()};
        std::istringstream lines(*config);
        for (std::string line; std::getline(lines, line);) {
            const size_t equals = line.find('=');
            if (line.empty() || line[0] == '#' || equals == std::string::npos) {
                continue;
            }
            const std::string key = trim(std::string_view(line).substr(0, equals));
            const std::string value = trim(std::string_view(line).substr(equals + 1));
            if (key == "name" && !value.empty()) {
                info.name = value;
            } else if (key == "description") {
                info.description = value;
            }
        }
        found.push_back(std::move(info));
    }
    std::sort(found.begin(), found.end(), [](const TemplateInfo &a, const TemplateInfo &b) { return a.id < b.id; });
    return found;
}

bool isValidProjectName(std::string_view name, std::string *why) {
    auto fail = [&](const char *reason) {
        if (why != nullptr) {
            *why = reason;
        }
        return false;
    };
    if (name.empty()) {
        return fail("the project name is empty");
    }
    if (name.size() > 64) {
        return fail("the project name is longer than 64 characters");
    }
    for (const char c : name) {
        if (static_cast<unsigned char>(c) < 0x20 || std::string_view("<>:\"/\\|?*").find(c) != std::string_view::npos) {
            return fail("the project name contains a character a folder name cannot have (< > : \" / \\ | ? * or a control character)");
        }
    }
    if (name.front() == ' ' || name.front() == '.' || name.back() == ' ' || name.back() == '.') {
        return fail("the project name starts or ends with a space or a dot");
    }
    std::string upper(name.substr(0, name.find('.')));
    std::transform(upper.begin(), upper.end(), upper.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    static constexpr std::array<std::string_view, 22> RESERVED = {"CON",  "PRN",  "AUX",  "NUL",  "COM1", "COM2", "COM3", "COM4",
                                                                  "COM5", "COM6", "COM7", "COM8", "COM9", "LPT1", "LPT2", "LPT3",
                                                                  "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9"};
    if (std::find(RESERVED.begin(), RESERVED.end(), upper) != RESERVED.end()) {
        return fail("Windows reserves that name");
    }
    return true;
}

std::string canonicalTemplateId(std::string_view id) {
    return id == "empty" || id == "game_code" ? std::string(DEFAULT_TEMPLATE_ID) : std::string(id);
}

std::string projectIdentifier(std::string_view name) {
    std::string ident(name);
    for (char &c : ident) {
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_') {
            c = '_';
        }
    }
    if (ident.empty() || std::isdigit(static_cast<unsigned char>(ident.front()))) {
        ident.insert(ident.begin(), '_');
    }
    return ident;
}

bool copyTemplateFolder(const fs::path &source, const fs::path &destinationRoot, std::string_view name, std::string *error) {
    const auto fail = [&](std::string message) {
        if (error != nullptr) {
            *error = std::move(message);
        }
        return false;
    };
    std::error_code ec;
    const std::string version = engineVersion();
    const std::string ident = projectIdentifier(name);
    fs::create_directories(destinationRoot, ec);
    for (const fs::directory_entry &entry : fs::recursive_directory_iterator(source, ec)) {
        std::error_code entryError;
        const fs::path relative = fs::relative(entry.path(), source, entryError);
        if (relative == "template.cfg") {
            continue;
        }
        std::string fileName = relative.generic_string();
        replaceAll(fileName, "__name__", name);
        const fs::path destination = destinationRoot / fs::path(fileName);
        if (entry.is_directory()) {
            fs::create_directories(destination, entryError);
        } else if (entry.is_regular_file() && !fs::exists(destination, entryError)) {
            fs::create_directories(destination.parent_path(), entryError);
            bool copied = false;
            if (isTextFile(entry.path())) {
                if (std::optional<std::string> text = readAll(entry.path())) {
                    replaceAll(*text, "{{name}}", name);
                    replaceAll(*text, "{{ident}}", ident);
                    replaceAll(*text, "{{engineVersion}}", version);
                    copied = writeAll(destination, *text);
                }
            } else {
                copied = fs::copy_file(entry.path(), destination, fs::copy_options::overwrite_existing, entryError);
            }
            if (!copied) {
                return fail("cannot write '" + destination.string() + "'");
            }
        }
        if (entryError) {
            return fail(entryError.message());
        }
    }
    if (ec) { // the iterator itself failed (the folder is gone)
        return fail("cannot read '" + source.string() + "': " + ec.message());
    }
    return true;
}

bool addCodeScaffold(const fs::path &templatesRoot, const fs::path &projectRoot, std::string_view name, std::string *module, std::string *error) {
    STOK_PROFILE_ZONE("add code scaffold");
    if (module != nullptr) {
        *module = projectIdentifier(name);
    }
    std::error_code ec;
    if (fs::exists(projectRoot / "code" / "CMakeLists.txt", ec)) {
        return true;
    }
    const fs::path source = templatesRoot / std::string(DEFAULT_TEMPLATE_ID) / "code";
    if (!fs::is_directory(source, ec)) {
        if (error != nullptr) {
            *error = "the template folder '" + source.string() + "' is missing, so the game code cannot be added";
        }
        return false;
    }
    if (!copyTemplateFolder(source, projectRoot / "code", name, error)) {
        return false;
    }
    STOK_LOG_INFO(Editor, "added the game code scaffold to '{}' (module {})", projectRoot.string(), projectIdentifier(name));
    return true;
}

CreateProjectResult createProjectFromTemplate(const TemplateInfo &projectTemplate, const fs::path &parent, std::string_view name) {
    STOK_PROFILE_ZONE("create project");
    CreateProjectResult result;
    auto fail = [&](std::string message, bool badArguments) {
        result.error = std::move(message);
        result.badArguments = badArguments;
        result.projectFile.reset();
        return result;
    };
    std::string why;
    if (!isValidProjectName(name, &why)) {
        return fail(why, true);
    }
    const fs::path target = parent / std::string(name);
    std::error_code error;
    const bool existed = fs::exists(target, error);
    if (existed && (!fs::is_directory(target, error) || !fs::is_empty(target, error))) {
        return fail("'" + target.string() + "' already exists and is not an empty folder", true);
    }

    bool createdTarget = false;
    auto undo = [&] {
        if (createdTarget) {
            std::error_code ignored;
            fs::remove_all(target, ignored);
        }
    };
    if (!existed) {
        if (!fs::create_directories(target, error)) {
            return fail("cannot create '" + target.string() + "': " + error.message(), false);
        }
        createdTarget = true;
    }

    std::string copyError;
    if (!copyTemplateFolder(projectTemplate.folder, target, name, &copyError)) {
        undo();
        return fail("cannot copy the template '" + projectTemplate.id + "': " + copyError, false);
    }
    fs::create_directories(target / "scenes", error);
    fs::create_directories(target / "assets", error);

    const fs::path projectFile = target / (std::string(name) + ".stokproj");
    if (!fs::exists(projectFile)) {
        undo();
        return fail("the template '" + projectTemplate.id + "' has no __name__.stokproj", false);
    }
    result.projectFile = projectFile;
    STOK_LOG_INFO(Editor, "created project '{}' from the template '{}' in {}", name, projectTemplate.id, target.string());
    return result;
}

} // namespace stok::editor
