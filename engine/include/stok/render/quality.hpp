#pragma once

#include "stok/core/export.hpp"

#include <span>
#include <string>
#include <string_view>

// Quality presets (Task 11.0, decision 091). `render.quality` (low, medium, high, ultra; saved;
// default high) picks one column of a table of cvar values; applyQualityPreset writes that column
// into the cvar layer CVarLayer::Preset, the lowest layer, so engine.cfg, project.cfg, user.cfg and
// --set all override a single value of the preset. `high` is what the cvars defaulted to before
// Phase 11; every Phase 11 feature adds a row.
//
//   registerRenderCVars(cvars);            // registers render.quality with the other render cvars
//   ... load the config layers ...
//   applyQualityPreset(cvars, &error);     // reads render.quality, fills the Preset layer

namespace stok {

class CVarRegistry;

enum class QualityLevel { Low, Medium, High, Ultra, Count_ };

STOK_API const char *qualityLevelName(QualityLevel level);
STOK_API bool parseQualityLevel(const std::string &text, QualityLevel *out, std::string *error);

// One row of the table: the cvar and its value (as config text) for each level in QualityLevel
// order.
struct QualityPresetRow {
    const char *cvar;
    const char *values[static_cast<int>(QualityLevel::Count_)];
};
STOK_API std::span<const QualityPresetRow> qualityPresetTable();

// Clears the Preset layer and sets every row of the table for `level`. False with the reason if a
// cvar of the table is not registered or refuses its value (the rows before it stay set).
STOK_API bool applyQualityPreset(CVarRegistry &cvars, QualityLevel level, std::string *error);
// The same with the level read from the cvar render.quality.
STOK_API bool applyQualityPreset(CVarRegistry &cvars, std::string *error);

// Task 11.11, the settings menu. setQualityLevel stores the level in render.quality (User layer,
// saved), refills the Preset layer and pins every cvar of the table to the level's value in the
// User layer, so individual toggles made before the pick are gone and a later toggle stands out.
// qualityIsCustom: some effective value of the table differs from the column of the chosen level (a
// toggle, a config file or --set), the menu shows "custom". Most rows are read every frame by the
// player; qualityStartSignature joins the effective values of those that are read only when the
// renderer is created (shadow map and atlas size, anisotropy, particle pool). The player stores it
// at start; a different signature later means "restart needed".
STOK_API bool setQualityLevel(CVarRegistry &cvars, QualityLevel level, std::string *error);
STOK_API bool qualityIsCustom(const CVarRegistry &cvars);
STOK_API bool qualityRowNeedsRestart(std::string_view cvar);
STOK_API std::string qualityStartSignature(const CVarRegistry &cvars);

} // namespace stok
