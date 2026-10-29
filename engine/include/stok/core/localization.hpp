#pragma once

#include "stok/core/export.hpp"
#include "stok/core/vfs.hpp"

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

// Localization (Task 13.8, decision 127): one string table per language in project://loc/<lang>.json, a flat object of key -> text.
//
//   { "menu.start": "Starten", "ammo": "Munition: {0} / {1}", "enemies.one": "{0} Gegner", "enemies.other": "{0} Gegner" }
//
// `{0}`, `{1}` ... are replaced by the arguments of tr(); `{{` and `}}` write a literal brace. A plural form is the key plus ".one" or ".other"
// (trPlural(key, n) takes ".one" for n == 1 and ".other" otherwise; {0} is n, the other arguments follow as {1}...). setLanguage loads the table
// and the fallback language table (the project file setting "fallbackLanguage", "en" by default); a key missing from the active table is
// looked up in the fallback, and a key missing from both is logged once (log category `loc`) and returned as the key. A table that is not a
// JSON object of strings is refused as a whole (setLanguage returns false, the running language stays).
//
// RmlUi documents write `{{tr:menu.start}}`; UiRuntime runs substitute() on every .rml file it reads and reloads its documents when revision()
// changes. Main thread only.

namespace stok {

class FrameStats;
class CVarRegistry;

class STOK_API Localization {
  public:
    // `directory` is a virtual path such as "project://loc". The file system must outlive this object.
    explicit Localization(Vfs &vfs, std::string directory = "project://loc");

    void setFallbackLanguage(std::string language); // takes effect at the next setLanguage
    // Loads `language` (and the fallback). False (reason in `error`) if the language table is missing or bad; nothing changes then.
    bool setLanguage(std::string_view language, std::string *error);
    const std::string &language() const { return language_; }
    const std::string &fallbackLanguage() const { return fallback_; }
    // The languages that have a table (file names in the folder without ".json"), sorted.
    std::vector<std::string> languages() const;
    // Counts up with every successful setLanguage; a user of translated text reloads when it changes.
    uint64_t revision() const { return revision_; }

    std::string tr(std::string_view key, const std::vector<std::string> &args = {});
    std::string trPlural(std::string_view key, int64_t count, const std::vector<std::string> &args = {});
    // Replaces every `{{tr:key}}` in `text` (a key ends at `}}`).
    std::string substitute(std::string_view text);

    // Parses a table (also for tools and tests). False with the reason for anything but an object of strings.
    static bool parseTable(std::string_view json, std::map<std::string, std::string, std::less<>> *out, std::string *error);
    static std::string format(std::string_view pattern, const std::vector<std::string> &args);

    // loc.keys (keys in the active table), loc.missing (distinct keys asked for and found nowhere), loc.language_changes, loc.lookups
    void publishStats(FrameStats &out) const;

  private:
    using Table = std::map<std::string, std::string, std::less<>>;
    bool load(const std::string &language, Table *out, std::string *error) const;
    const std::string *find(std::string_view key) const;

    Vfs &vfs_;
    std::string directory_;
    std::string language_;
    std::string fallback_ = "en";
    Table table_, fallbackTable_;
    std::set<std::string, std::less<>> missing_;
    uint64_t revision_ = 0;
    int64_t languageChanges_ = 0;
    int64_t lookups_ = 0;
};

STOK_API void registerLocalizationCVars(CVarRegistry &registry); // game.language, once

} // namespace stok
