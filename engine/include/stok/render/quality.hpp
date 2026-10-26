#pragma once

#include "stok/core/export.hpp"

#include <span>
#include <string>

// Quality presets (Task 11.0, decision 091). `render.quality` (low, medium, high, ultra; saved; default high) picks one column of a table of cvar
// values; applyQualityPreset writes that column into the cvar layer CVarLayer::Preset, the lowest layer, so engine.cfg, project.cfg, user.cfg and
// --set all override a single value of the preset. `high` is what the cvars defaulted to before Phase 11; every Phase 11 feature adds a row.
//
//   registerRenderCVars(cvars);            // registers render.quality with the other render cvars
//   ... load the config layers ...
//   applyQualityPreset(cvars, &error);     // reads render.quality, fills the Preset layer

namespace stok {

class CVarRegistry;

enum class QualityLevel { Low, Medium, High, Ultra, Count_ };

STOK_API const char *qualityLevelName(QualityLevel level);
STOK_API bool parseQualityLevel(const std::string &text, QualityLevel *out, std::string *error);

// One row of the table: the cvar and its value (as config text) for each level in QualityLevel order.
struct QualityPresetRow {
    const char *cvar;
    const char *values[static_cast<int>(QualityLevel::Count_)];
};
STOK_API std::span<const QualityPresetRow> qualityPresetTable();

// Clears the Preset layer and sets every row of the table for `level`. False with the reason if a cvar of the table is not registered or refuses
// its value (the rows before it stay set).
STOK_API bool applyQualityPreset(CVarRegistry &cvars, QualityLevel level, std::string *error);
// The same with the level read from the cvar render.quality.
STOK_API bool applyQualityPreset(CVarRegistry &cvars, std::string *error);

} // namespace stok
