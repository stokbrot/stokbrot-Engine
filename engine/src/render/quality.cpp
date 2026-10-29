#include "stok/render/quality.hpp"

#include "stok/core/cvar.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"

#include <array>
#include <format>

STOK_DECLARE_LOG_CATEGORY(Render)

namespace stok {

namespace {

// low, medium, high, ultra. `high` equals the code default of every cvar (the engine default is
// high, decision 091): a feature that is on in `high` has its cvar default on.
constexpr std::array QUALITY_TABLE = {
    QualityPresetRow{"render.shadow.size", {"1024", "2048", "2048", "4096"}},
    QualityPresetRow{"render.shadow.pcf", {"0", "1", "1", "2"}},
    QualityPresetRow{"render.shadow.atlas_size", {"1024", "2048", "2048", "4096"}},
    QualityPresetRow{"render.shadow.atlas_budget", {"4", "8", "16", "32"}},
    QualityPresetRow{"render.max_anisotropy", {"4", "8", "16", "16"}},
    QualityPresetRow{"render.bloom.strength", {"0", "0.04", "0.04", "0.04"}},
    QualityPresetRow{"render.taa",
                     {"false", "true", "true",
                      "true"}}, // Task 11.2: +0.28 ms on `level` at 1080p (with the motion vectors)
    QualityPresetRow{"render.gtao", {"false", "true", "true", "true"}}, // Task 11.7 (decision 098)
    QualityPresetRow{"render.reflection_probes",
                     {"false", "true", "true", "true"}}, // Task 11.8a (decision 100)
    QualityPresetRow{
        "render.lightmaps",
        {"true", "true", "true", "true"}}, // Task 11.9c (decision 105): one texture fetch per lit
                                           // fragment of a baked draw, nothing without a bake
    QualityPresetRow{"render.ssr",
                     {"false", "false", "false",
                      "false"}}, // Task 11.8b (decision 102): off in every preset, measured +1.7 ms
                                 // (level) to +3.9 ms (ssr scene) at 1080p
    QualityPresetRow{"render.fog",
                     {"false", "false", "false",
                      "false"}}, // Task 11.10 (decision 106): an opt-in look (a default density
                                 // would change every scene); the cost is in decision 106
    QualityPresetRow{"render.dof",
                     {"false", "false", "false",
                      "false"}}, // Task 13.2b (decision 129): an opt-in look, like the fog
    QualityPresetRow{"render.dof.samples", {"8", "12", "16", "24"}},
    QualityPresetRow{"render.motion_blur", {"false", "false", "false", "false"}},
    QualityPresetRow{"render.motion_blur.samples", {"6", "8", "12", "16"}},
    QualityPresetRow{"render.decals", {"true", "true", "true", "true"}}, // Task 11.5 (decision 096)
    QualityPresetRow{"render.particles",
                     {"true", "true", "true", "true"}}, // Task 11.6 (decision 097)
    QualityPresetRow{"render.particles.max",
                     {"4096", "8192", "16384",
                      "32768"}}, // the pool: more particles cost more in the sim and compact passes
    QualityPresetRow{
        "render.clustered",
        {"true", "true", "true",
         "true"}}, // Task 11.4: 10.3 -> 1.9 ms on many_lights, level 1.58 -> 1.54 ms (decision 095)
    QualityPresetRow{
        "render.scale",
        {"0.67", "0.77", "1",
         "1"}}, // Task 11.3: the scene renders smaller on low and medium, TAA/FSR 1 upscale
};

constexpr const char *LEVEL_NAMES[] = {"low", "medium", "high", "ultra"};

} // namespace

const char *qualityLevelName(QualityLevel level) {
    const int index = static_cast<int>(level);
    return (index >= 0 && index < static_cast<int>(QualityLevel::Count_)) ? LEVEL_NAMES[index]
                                                                          : "?";
}

bool parseQualityLevel(const std::string &text, QualityLevel *out, std::string *error) {
    for (int i = 0; i < static_cast<int>(QualityLevel::Count_); ++i) {
        if (text == LEVEL_NAMES[i]) {
            *out = static_cast<QualityLevel>(i);
            return true;
        }
    }
    if (error) {
        *error = std::format("unknown quality level '{}' (low, medium, high, ultra)", text);
    }
    return false;
}

std::span<const QualityPresetRow> qualityPresetTable() {
    return QUALITY_TABLE;
}

bool applyQualityPreset(CVarRegistry &cvars, QualityLevel level, std::string *error) {
    STOK_PROFILE_ZONE("applyQualityPreset");
    cvars.clearLayer(CVarLayer::Preset);
    for (const QualityPresetRow &row : QUALITY_TABLE) {
        std::string reason;
        if (!cvars.setFromString(row.cvar, row.values[static_cast<int>(level)], CVarLayer::Preset,
                                 &reason)) {
            if (error) {
                *error = std::format("quality preset {}: {}", qualityLevelName(level), reason);
            }
            return false;
        }
    }
    STOK_LOG_INFO(Render, "quality preset {} ({} values)", qualityLevelName(level),
                  QUALITY_TABLE.size());
    return true;
}

bool applyQualityPreset(CVarRegistry &cvars, std::string *error) {
    const auto info = cvars.info("render.quality");
    if (!info) {
        if (error) {
            *error = "render.quality is not registered";
        }
        return false;
    }
    QualityLevel level = QualityLevel::High;
    if (!parseQualityLevel(std::get<std::string>(info->value), &level, error)) {
        return false;
    }
    return applyQualityPreset(cvars, level, error);
}

bool setQualityLevel(CVarRegistry &cvars, QualityLevel level, std::string *error) {
    STOK_PROFILE_ZONE("setQualityLevel");
    if (!cvars.setFromString("render.quality", qualityLevelName(level), CVarLayer::User, error) ||
        !applyQualityPreset(cvars, level, error)) {
        return false;
    }
    for (const QualityPresetRow &row : QUALITY_TABLE) {
        if (!cvars.setFromString(row.cvar, row.values[static_cast<int>(level)], CVarLayer::User,
                                 error)) {
            return false;
        }
    }
    return true;
}

bool qualityIsCustom(const CVarRegistry &cvars) {
    const auto quality = cvars.info("render.quality");
    QualityLevel level = QualityLevel::High;
    if (!quality || !parseQualityLevel(std::get<std::string>(quality->value), &level, nullptr)) {
        return true;
    }
    for (const QualityPresetRow &row : QUALITY_TABLE) {
        const auto info = cvars.info(row.cvar);
        if (!info || cvarValueToText(info->value) != row.values[static_cast<int>(level)]) {
            return true;
        }
    }
    return false;
}

bool qualityRowNeedsRestart(std::string_view cvar) {
    return cvar == "render.shadow.size" || cvar == "render.shadow.atlas_size" ||
           cvar == "render.max_anisotropy" || cvar == "render.particles.max";
}

std::string qualityStartSignature(const CVarRegistry &cvars) {
    std::string signature;
    for (const QualityPresetRow &row : QUALITY_TABLE) {
        if (qualityRowNeedsRestart(row.cvar)) {
            const auto info = cvars.info(row.cvar);
            signature += info ? cvarValueToText(info->value) : std::string("?");
            signature += ';';
        }
    }
    return signature;
}

} // namespace stok
