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

} // namespace stok::editor
