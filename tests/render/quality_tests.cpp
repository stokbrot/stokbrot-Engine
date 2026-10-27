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
        CHECK_MESSAGE(stok::cvarValueToText(info->defaultValue) ==
                          row.values[static_cast<int>(QualityLevel::High)],
                      row.cvar);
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
    REQUIRE(cvars.setFromString("render.shadow.size", "512", CVarLayer::Project,
                                &error)); // project.cfg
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
        CHECK(stok::parseQualityLevel(stok::qualityLevelName(static_cast<QualityLevel>(i)), &level,
                                      nullptr));
        CHECK(static_cast<int>(level) == i);
    }
    CVarRegistry cvars;
    stok::registerRenderCVars(cvars);
    std::string error;
    CHECK_FALSE(cvars.setFromString("render.quality", "extreme", CVarLayer::Runtime, &error));
    CHECK(error.find("extreme") != std::string::npos);
}

TEST_CASE("Quality: picking a level sets the cvars as the table says and custom shows deviations") {
    CVarRegistry cvars;
    stok::registerRenderCVars(cvars);
    std::string error;
    REQUIRE_MESSAGE(stok::applyQualityPreset(cvars, &error), error);
    CHECK_FALSE(stok::qualityIsCustom(cvars)); // the default is high

    for (int i = 0; i < static_cast<int>(QualityLevel::Count_); ++i) {
        const QualityLevel level = static_cast<QualityLevel>(i);
        REQUIRE_MESSAGE(stok::setQualityLevel(cvars, level, &error), error);
        CHECK(std::get<std::string>(cvars.info("render.quality")->value) ==
              stok::qualityLevelName(level));
        for (const stok::QualityPresetRow &row : stok::qualityPresetTable()) {
            CHECK_MESSAGE(stok::cvarValueToText(cvars.info(row.cvar)->value) == row.values[i],
                          row.cvar);
        }
        CHECK_FALSE(stok::qualityIsCustom(cvars));
    }

    // a toggle made in the menu (User layer) makes the level "custom"; switching the level takes it
    // back
    REQUIRE(stok::setQualityLevel(cvars, QualityLevel::Ultra, &error));
    REQUIRE(cvars.setFromString("render.taa", "false", CVarLayer::User, &error));
    CHECK(stok::qualityIsCustom(cvars));
    REQUIRE(stok::setQualityLevel(cvars, QualityLevel::Ultra, &error));
    CHECK_FALSE(stok::qualityIsCustom(cvars));
    CHECK(std::get<bool>(cvars.info("render.taa")->value));
}

TEST_CASE("Quality: the start-time signature changes only with the cvars read at start") {
    CVarRegistry cvars;
    stok::registerRenderCVars(cvars);
    std::string error;
    REQUIRE(stok::setQualityLevel(cvars, QualityLevel::High, &error));
    const std::string atStart = stok::qualityStartSignature(cvars);
    REQUIRE(cvars.setFromString("render.taa", "false", CVarLayer::User, &error));
    REQUIRE(cvars.setFromString("render.scale", "0.5", CVarLayer::User, &error));
    CHECK(stok::qualityStartSignature(cvars) == atStart);
    REQUIRE(stok::setQualityLevel(cvars, QualityLevel::Low, &error));
    CHECK(stok::qualityStartSignature(cvars) !=
          atStart); // shadow map size and particle pool differ
    REQUIRE(stok::setQualityLevel(cvars, QualityLevel::High, &error));
    CHECK(stok::qualityStartSignature(cvars) == atStart);
}
