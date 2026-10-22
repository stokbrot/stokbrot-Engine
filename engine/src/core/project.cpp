#include "stok/core/project.hpp"

#include "stok/core/profile.hpp"
#include "stok/core/version.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>
#include <fstream>
#include <vector>

namespace stok {

namespace {

constexpr const char *PROJECT_EXTENSION = ".stokproj";

struct Version {
    int major = 0;
    int minor = 0;
    int patch = 0;
};

// "major.minor.patch", digits only
std::optional<Version> parseVersion(std::string_view text) {
    Version version;
    int *parts[] = {&version.major, &version.minor, &version.patch};
    for (int i = 0; i < 3; ++i) {
        const size_t end = (i < 2) ? text.find('.') : text.size();
        if (end == std::string_view::npos || end == 0) {
            return std::nullopt;
        }
        const std::string_view part = text.substr(0, end);
        auto [pointer, ec] = std::from_chars(part.data(), part.data() + part.size(), *parts[i]);
        if (ec != std::errc{} || pointer != part.data() + part.size() || *parts[i] < 0) {
            return std::nullopt;
        }
        text = (i < 2) ? text.substr(end + 1) : std::string_view{};
    }
    return version;
}

bool isCompatible(const Version &project, const Version &engine) {
    if (engine.major == 0) {
        return project.major == 0 && project.minor == engine.minor;
    }
    return project.major == engine.major && project.minor <= engine.minor;
}

// "project-relative path that stays inside `root`"; empty result means it does not
std::optional<std::filesystem::path> resolveInside(const std::filesystem::path &root,
                                                   std::string_view relativePath) {
    const std::filesystem::path relative(relativePath);
    if (relative.empty() || relative.is_absolute() || relative.has_root_name() ||
        relative.has_root_directory()) {
        return std::nullopt;
    }
    std::filesystem::path joined = (root / relative).lexically_normal();
    const std::filesystem::path inside = joined.lexically_relative(root);
    if (inside.empty() || *inside.begin() == "..") {
        return std::nullopt;
    }
    if (!joined.has_filename()) {
        joined = joined.parent_path(); // "a/" and "." come back without a trailing separator
    }
    return joined;
}

ProjectLoadResult failure(const std::filesystem::path &file, const std::string &message) {
    return {std::nullopt, file.string() + ": " + message};
}

} // namespace

ProjectLoadResult Project::load(const std::filesystem::path &fileOrFolder) {
    STOK_PROFILE_ZONE("Project::load");
    std::error_code ec;
    std::filesystem::path file = fileOrFolder;

    if (std::filesystem::is_directory(fileOrFolder, ec)) {
        std::vector<std::filesystem::path> found;
        for (const auto &entry : std::filesystem::directory_iterator(fileOrFolder, ec)) {
            if (entry.is_regular_file() && entry.path().extension() == PROJECT_EXTENSION) {
                found.push_back(entry.path());
            }
        }
        std::sort(found.begin(), found.end());
        if (found.empty()) {
            return failure(fileOrFolder, std::string("no ") + PROJECT_EXTENSION + " file in this folder");
        }
        if (found.size() > 1) {
            std::string names;
            for (const auto &path : found) {
                names += (names.empty() ? "" : ", ") + path.filename().string();
            }
            return failure(fileOrFolder, "more than one project file in this folder (" + names +
                                             "); pass one of them");
        }
        file = found.front();
    } else if (!std::filesystem::is_regular_file(fileOrFolder, ec)) {
        return failure(fileOrFolder, "no such file or folder");
    } else if (fileOrFolder.extension() != PROJECT_EXTENSION) {
        return failure(fileOrFolder, std::string("not a ") + PROJECT_EXTENSION + " file");
    }

    std::ifstream stream(file, std::ios::binary);
    if (!stream) {
        return failure(file, "cannot open file");
    }
    nlohmann::json document;
    try {
        document = nlohmann::json::parse(stream);
    } catch (const nlohmann::json::parse_error &e) {
        return failure(file, std::string("invalid JSON: ") + e.what());
    }
    if (!document.is_object()) {
        return failure(file, "expected a JSON object at the top level");
    }

    // required string fields
    auto requireString = [&](const char *key, std::string &out) -> std::string {
        if (!document.contains(key)) {
            return std::string("missing required field \"") + key + "\"";
        }
        if (!document[key].is_string() || document[key].get<std::string>().empty()) {
            return std::string("field \"") + key + "\" must be a non-empty string";
        }
        out = document[key].get<std::string>();
        return {};
    };

    Project project;
    const std::pair<const char *, std::string *> requiredFields[] = {
        {"name", &project.name_},
        {"engineVersion", &project.engineVersion_},
        {"startScene", &project.startScene_},
    };
    for (const auto &[key, out] : requiredFields) {
        if (std::string error = requireString(key, *out); !error.empty()) {
            return failure(file, error);
        }
    }

    const auto projectVersion = parseVersion(project.engineVersion_);
    if (!projectVersion) {
        return failure(file, "field \"engineVersion\" must look like \"0.1.0\", got \"" +
                                 project.engineVersion_ + "\"");
    }
    const auto engineVersion = parseVersion(stok::engineVersion());
    if (!engineVersion || !isCompatible(*projectVersion, *engineVersion)) {
        return failure(file, "project \"" + project.name_ + "\" was made for engine " +
                                 project.engineVersion_ + ", but this is engine " +
                                 stok::engineVersion());
    }

    project.file_ = std::filesystem::absolute(file).lexically_normal();
    project.root_ = project.file_.parent_path();
    if (!resolveInside(project.root_, project.startScene_)) {
        return failure(file, "field \"startScene\" must be a relative path inside the project, got \"" +
                                 project.startScene_ + "\"");
    }

    if (document.contains("settings")) {
        const auto &settings = document["settings"];
        if (!settings.is_object()) {
            return failure(file, "field \"settings\" must be an object");
        }
        for (const auto &[key, value] : settings.items()) {
            if (value.is_boolean()) {
                project.settings_[key] = value.get<bool>();
            } else if (value.is_number_integer()) {
                project.settings_[key] = value.get<int64_t>();
            } else if (value.is_number()) {
                project.settings_[key] = value.get<double>();
            } else if (value.is_string()) {
                project.settings_[key] = value.get<std::string>();
            } else {
                return failure(file, "setting \"" + key + "\" must be a boolean, number or string");
            }
        }
    }

    return {std::move(project), {}};
}

std::optional<Project::SettingValue> Project::setting(std::string_view key) const {
    const auto it = settings_.find(key);
    if (it == settings_.end()) {
        return std::nullopt;
    }
    return it->second;
}

bool Project::setStartScene(std::string_view relativePath, std::string *error) {
    if (!resolveInside(root_, relativePath)) {
        if (error) {
            *error = "the start scene must be a relative path inside the project";
        }
        return false;
    }
    startScene_ = std::string(relativePath);
    return true;
}

void Project::setSetting(std::string_view key, SettingValue value) { settings_[std::string(key)] = std::move(value); }

bool Project::removeSetting(std::string_view key) {
    const auto it = settings_.find(key);
    if (it == settings_.end()) {
        return false;
    }
    settings_.erase(it);
    return true;
}

bool Project::save(std::string *error) const {
    STOK_PROFILE_ZONE("Project::save");
    nlohmann::json document;
    {
        std::ifstream stream(file_, std::ios::binary);
        if (!stream) {
            if (error) {
                *error = "cannot open " + file_.string();
            }
            return false;
        }
        try {
            document = nlohmann::json::parse(stream);
        } catch (const nlohmann::json::parse_error &e) {
            if (error) {
                *error = file_.string() + ": invalid JSON: " + e.what();
            }
            return false;
        }
    }
    document["startScene"] = startScene_;
    nlohmann::json settings = nlohmann::json::object();
    for (const auto &[key, value] : settings_) {
        std::visit([&](const auto &v) { settings[key] = v; }, value);
    }
    document["settings"] = std::move(settings);
    const std::filesystem::path temp = file_.string() + ".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out << document.dump(2) << '\n';
        if (!out) {
            if (error) {
                *error = "cannot write " + temp.string();
            }
            return false;
        }
    }
    std::error_code ec;
    std::filesystem::rename(temp, file_, ec); // rename over an existing file replaces it on Windows with std::filesystem
    if (ec) {
        if (error) {
            *error = "cannot replace " + file_.string() + ": " + ec.message();
        }
        return false;
    }
    return true;
}

std::optional<std::filesystem::path> Project::resolve(std::string_view relativePath) const {
    return resolveInside(root_, relativePath);
}

} // namespace stok
