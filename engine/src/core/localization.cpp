#include "stok/core/localization.hpp"

#include "stok/core/cvar.hpp"
#include "stok/core/frame_stats.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>

namespace stok {

namespace {

STOK_DEFINE_LOG_CATEGORY(Loc, "loc")

} // namespace

Localization::Localization(Vfs &vfs, std::string directory) : vfs_(vfs), directory_(std::move(directory)) {
    while (directory_.size() > 1 && directory_.back() == '/') {
        directory_.pop_back();
    }
}

void Localization::setFallbackLanguage(std::string language) {
    fallback_ = std::move(language);
}

bool Localization::parseTable(std::string_view json, std::map<std::string, std::string, std::less<>> *out, std::string *error) {
    nlohmann::json parsed = nlohmann::json::parse(json, nullptr, false);
    if (parsed.is_discarded() || !parsed.is_object()) {
        if (error != nullptr) {
            *error = "not a JSON object";
        }
        return false;
    }
    std::map<std::string, std::string, std::less<>> table;
    for (const auto &[key, value] : parsed.items()) {
        if (!value.is_string()) {
            if (error != nullptr) {
                *error = "the value of \"" + key + "\" is not a string";
            }
            return false;
        }
        table.emplace(key, value.get<std::string>());
    }
    *out = std::move(table);
    return true;
}

bool Localization::load(const std::string &language, Table *out, std::string *error) const {
    const std::string path = directory_ + "/" + language + ".json";
    std::string readError;
    const std::optional<std::string> text = vfs_.readText(path, &readError);
    if (!text) {
        if (error != nullptr) {
            *error = path + ": " + readError;
        }
        return false;
    }
    std::string parseError;
    if (!parseTable(*text, out, &parseError)) {
        if (error != nullptr) {
            *error = path + ": " + parseError;
        }
        return false;
    }
    return true;
}

bool Localization::setLanguage(std::string_view language, std::string *error) {
    STOK_PROFILE_ZONE("loc setLanguage");
    const std::string name(language);
    Table table, fallbackTable;
    std::string message;
    if (!load(name, &table, &message)) {
        STOK_LOG_ERROR(Loc, "language {} refused: {}", name, message);
        if (error != nullptr) {
            *error = message;
        }
        return false;
    }
    if (fallback_ != name && !load(fallback_, &fallbackTable, &message)) {
        STOK_LOG_WARN(Loc, "fallback language {} not usable: {}", fallback_, message);
    }
    table_ = std::move(table);
    fallbackTable_ = std::move(fallbackTable);
    language_ = name;
    missing_.clear();
    ++revision_;
    ++languageChanges_;
    STOK_LOG_INFO(Loc, "language {}: {} keys", language_, table_.size());
    return true;
}

std::vector<std::string> Localization::languages() const {
    std::vector<std::string> out;
    std::string error;
    if (auto entries = vfs_.listDirectory(directory_, &error)) {
        for (const VfsEntry &entry : *entries) {
            if (entry.name.size() > 5 && entry.name.ends_with(".json")) {
                out.push_back(entry.name.substr(0, entry.name.size() - 5));
            }
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

const std::string *Localization::find(std::string_view key) const {
    if (auto it = table_.find(key); it != table_.end()) {
        return &it->second;
    }
    if (auto it = fallbackTable_.find(key); it != fallbackTable_.end()) {
        return &it->second;
    }
    return nullptr;
}

std::string Localization::format(std::string_view pattern, const std::vector<std::string> &args) {
    std::string out;
    out.reserve(pattern.size());
    for (size_t i = 0; i < pattern.size(); ++i) {
        const char c = pattern[i];
        if ((c == '{' || c == '}') && i + 1 < pattern.size() && pattern[i + 1] == c) {
            out += c;
            ++i;
        } else if (c == '{') {
            const size_t close = pattern.find('}', i);
            bool number = close != std::string_view::npos && close > i + 1 && close - i < 8;
            for (size_t k = i + 1; number && k < close; ++k) {
                number = pattern[k] >= '0' && pattern[k] <= '9';
            }
            if (number) {
                const size_t index = static_cast<size_t>(std::stoul(std::string(pattern.substr(i + 1, close - i - 1))));
                if (index < args.size()) {
                    out += args[index];
                } else {
                    out.append(pattern.substr(i, close - i + 1)); // no such argument: left as written
                }
                i = close;
            } else {
                out += c;
            }
        } else {
            out += c;
        }
    }
    return out;
}

std::string Localization::tr(std::string_view key, const std::vector<std::string> &args) {
    ++lookups_;
    const std::string *text = find(key);
    if (text == nullptr) {
        if (missing_.emplace(key).second) {
            STOK_LOG_WARN(Loc, "missing key \"{}\" (language {})", key, language_);
        }
        return std::string(key);
    }
    return format(*text, args);
}

std::string Localization::trPlural(std::string_view key, int64_t count, const std::vector<std::string> &args) {
    std::vector<std::string> all;
    all.reserve(args.size() + 1);
    all.push_back(std::to_string(count));
    all.insert(all.end(), args.begin(), args.end());
    return tr(std::string(key) + (count == 1 ? ".one" : ".other"), all);
}

std::string Localization::substitute(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    size_t pos = 0;
    while (true) {
        const size_t open = text.find("{{tr:", pos);
        const size_t close = open == std::string_view::npos ? open : text.find("}}", open);
        if (close == std::string_view::npos) {
            out.append(text.substr(pos));
            return out;
        }
        out.append(text.substr(pos, open - pos));
        out += tr(text.substr(open + 5, close - open - 5));
        pos = close + 2;
    }
}

void Localization::publishStats(FrameStats &out) const {
    out.setCounter("loc.keys", static_cast<int64_t>(table_.size()));
    out.setCounter("loc.missing", static_cast<int64_t>(missing_.size()));
    out.setCounter("loc.language_changes", languageChanges_);
    out.setCounter("loc.lookups", lookups_);
}

void registerLocalizationCVars(CVarRegistry &registry) {
    if (registry.exists("game.language")) {
        return;
    }
    registry.add<std::string>("game.language", "", "Language of the game texts: a table project://loc/<language>.json; empty = the fallback language of the project (Task 13.8)");
}

} // namespace stok
