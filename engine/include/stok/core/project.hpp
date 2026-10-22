#pragma once

#include "stok/core/export.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

namespace stok {

struct ProjectLoadResult;

// A game project: a folder with a `<name>.stokproj` file, e.g.
//   { "name": "Sandbox", "engineVersion": "0.1.0", "startScene": "scenes/main.scene",
//     "settings": { "fixedTickRate": 60 } }
// Required: name (non-empty string), engineVersion ("major.minor.patch"), startScene (relative
// path inside the project). Optional: settings (object of bool/number/string values).
// Compatibility: while the engine is 0.x, major.minor must match exactly (patch is ignored);
// from 1.0 the major must match and the project's minor must not exceed the engine's.
class STOK_API Project {
  public:
    using SettingValue = std::variant<bool, int64_t, double, std::string>;

    // Loads a .stokproj file, or a folder that contains exactly one. On failure the result has
    // no project and a human-readable error that names the offending file.
    static ProjectLoadResult load(const std::filesystem::path &fileOrFolder);

    const std::string &name() const { return name_; }
    const std::string &engineVersion() const { return engineVersion_; }
    const std::string &startScene() const { return startScene_; }
    const std::filesystem::path &rootDirectory() const { return root_; }
    const std::filesystem::path &projectFile() const { return file_; }
    std::optional<SettingValue> setting(std::string_view key) const;

    // Task 6.8 (project settings): changes in memory; save() writes them into the .stokproj file, keeping every other field of the file as it is.
    // setStartScene refuses a path that is not inside the project.
    bool setStartScene(std::string_view relativePath, std::string *error);
    void setSetting(std::string_view key, SettingValue value);
    bool removeSetting(std::string_view key);
    const std::map<std::string, SettingValue, std::less<>> &settings() const { return settings_; }
    bool save(std::string *error) const;

    // Resolves a project-relative path ("scenes/main.scene") to an absolute path inside the
    // project folder. Returns nullopt for empty or absolute paths and for paths that leave the
    // folder ("../x"). This is the project loader's own check; other code uses project:// paths
    // through stok::Vfs, which is stricter and refuses links that leave the folder.
    std::optional<std::filesystem::path> resolve(std::string_view relativePath) const;

  private:
    std::string name_;
    std::string engineVersion_;
    std::string startScene_;
    std::filesystem::path root_;
    std::filesystem::path file_;
    std::map<std::string, SettingValue, std::less<>> settings_;
};

struct ProjectLoadResult {
    std::optional<Project> project;
    std::string error; // empty when `project` is set
};

} // namespace stok
