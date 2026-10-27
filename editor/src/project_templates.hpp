#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace stok::editor {

// A project template (Task 6.1): a folder under the engine's templates/ with a template.cfg (name, description) and the files a new project
// starts with. See templates/empty/template.cfg for the substitution rules.
struct TemplateInfo {
    std::string id; // the folder name: what --template takes
    std::string name;
    std::string description;
    std::filesystem::path folder;
};

// The templates under `root`, sorted by id. A folder without a readable template.cfg is skipped. Empty if `root` does not exist.
std::vector<TemplateInfo> listTemplates(const std::filesystem::path &root);

// A project name is also the folder and the .stokproj file name: 1..64 characters, none of < > : " / \ | ? * or a control character, no leading
// or trailing space or dot, and not a name Windows reserves (CON, NUL, COM1 ...). False and the reason in `why` otherwise.
bool isValidProjectName(std::string_view name, std::string *why);

struct CreateProjectResult {
    std::optional<std::filesystem::path> projectFile; // the new .stokproj
    std::string error;                                // empty on success
    bool badArguments = false;                        // the name or the target folder was the problem (a usage error), not the disk
};

// Creates <parent>/<name>/ from the template: copies its files (text files with {{name}}, {{ident}} (the name as an identifier) and {{engineVersion}} replaced, __name__ in a file
// name replaced by the name) and makes the folders scenes/ and assets/. Refuses an existing non-empty target folder. A failure removes
// what this call created.
CreateProjectResult createProjectFromTemplate(const TemplateInfo &projectTemplate, const std::filesystem::path &parent, std::string_view name);

// The id every project is made from (decision 119). The old ids "empty" and "game_code" still work on the command line and mean this one.
inline constexpr std::string_view DEFAULT_TEMPLATE_ID = "default";
std::string canonicalTemplateId(std::string_view id);

// {{ident}}: the project name as a C++ / CMake identifier (a game module's name): other characters become '_', a leading digit gets a '_' in front.
std::string projectIdentifier(std::string_view name);

// Copies `source` (a folder inside a template, or the template itself) into `destination`, replacing {{name}}, {{ident}} and {{engineVersion}} in text
// files and __name__ in file names. A file that exists in `destination` is kept. False and the reason in `error` if a file cannot be written.
bool copyTemplateFolder(const std::filesystem::path &source, const std::filesystem::path &destination, std::string_view name, std::string *error);

// Code on demand (decision 119): gives a project that has no code/ folder the scaffold from <templatesRoot>/default/code. `module` receives the
// module name (projectIdentifier of the project folder's name). Does nothing but report the name when code/CMakeLists.txt exists already.
bool addCodeScaffold(const std::filesystem::path &templatesRoot, const std::filesystem::path &projectRoot, std::string_view name, std::string *module,
                     std::string *error);

} // namespace stok::editor
