#include "stok/core/cvar.hpp"
#include "stok/render/quality.hpp"
#include "stok/render/renderer.hpp"

#include <doctest/doctest.h>

#include <string>

using stok::CVarLayer;
using stok::CVarRegistry;
using stok::QualityLevel;

TEST_CASE("Quality: high equals the code defaults of every row") {
    CVarRegistry cvars;
    stok::registerRenderCVars(cvars);
    for (const stok::QualityPresetRow &row : stok::qualityPresetTable()) {
        const auto info = cvars.info(row.cvar);
        REQUIRE_MESSAGE(info.has_value(), row.cvar);
        CHECK_MESSAGE(stok::cvarValueToText(info->defaultValue) == row.values[static_cast<int>(QualityLevel::High)], row.cvar);
    }
}

TEST_CASE("Quality: a preset fills the preset layer and every config layer still wins") {
    CVarRegistry cvars;
    stok::registerRenderCVars(cvars);
    std::string error;
    REQUIRE(cvars.setFromString("render.quality", "low", CVarLayer::User, &error));
    REQUIRE_MESSAGE(stok::applyQualityPreset(cvars, &error), error);
    CHECK(std::get<int64_t>(cvars.info("render.shadow.pcf")->value) == 0);
    CHECK(std::get<int64_t>(cvars.info("render.shadow.size")->value) == 1024);
    CHECK(*cvars.info("render.shadow.pcf")->layer == CVarLayer::Preset);

    REQUIRE(cvars.setFromString("render.shadow.pcf", "2", CVarLayer::Runtime, &error)); // --set
    CHECK(std::get<int64_t>(cvars.info("render.shadow.pcf")->value) == 2);
    REQUIRE(cvars.setFromString("render.shadow.size", "512", CVarLayer::Project, &error)); // project.cfg
    CHECK(std::get<int64_t>(cvars.info("render.shadow.size")->value) == 512);

    // switching the level replaces the whole preset layer
    REQUIRE_MESSAGE(stok::applyQualityPreset(cvars, QualityLevel::Ultra, &error), error);
    CHECK(std::get<int64_t>(cvars.info("render.shadow.atlas_budget")->value) == 32);
    CHECK(std::get<int64_t>(cvars.info("render.shadow.pcf")->value) == 2);
    CHECK(std::get<int64_t>(cvars.info("render.shadow.size")->value) == 512);
}

TEST_CASE("Quality: level names round-trip and a wrong name is refused") {
    for (int i = 0; i < static_cast<int>(QualityLevel::Count_); ++i) {
        QualityLevel level = QualityLevel::Low;
        CHECK(stok::parseQualityLevel(stok::qualityLevelName(static_cast<QualityLevel>(i)), &level, nullptr));
        CHECK(static_cast<int>(level) == i);
    }
    CVarRegistry cvars;
    stok::registerRenderCVars(cvars);
    std::string error;
    CHECK_FALSE(cvars.setFromString("render.quality", "extreme", CVarLayer::Runtime, &error));
    CHECK(error.find("extreme") != std::string::npos);
}
