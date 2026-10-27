#include "input_config.hpp"

#include <doctest/doctest.h>

using namespace stok;
using namespace stok::editor;

TEST_CASE("the default input config parses and validates") {
    std::string error;
    const InputJson doc = parseInputConfig(defaultInputConfigText(), &error);
    CHECK_MESSAGE(!doc.is_null(), error);
    CHECK(doc["contexts"][0]["actions"].size() == 7);
}

TEST_CASE("parseInputConfig rejects broken text and unknown keys") {
    std::string error;
    CHECK(parseInputConfig("{ nope", &error).is_null());
    CHECK(!error.empty());
    InputJson doc = parseInputConfig(defaultInputConfigText(), &error);
    REQUIRE(addInputAction(doc, 0, "Fire", ActionType::Button, &error));
    REQUIRE(addInputBinding(doc, 0, 7, {{"key", "NotAKey"}}));
    CHECK(!validateInputConfig(doc, &error));
    CHECK(!error.empty());
}

TEST_CASE("addInputAction refuses duplicates and bad names") {
    std::string error;
    InputJson doc = parseInputConfig(defaultInputConfigText(), &error);
    CHECK(!addInputAction(doc, 0, "Jump", ActionType::Button, &error));
    CHECK(!addInputAction(doc, 0, "", ActionType::Button, &error));
    CHECK(!addInputAction(doc, 0, "two words", ActionType::Button, &error));
    CHECK(!addInputAction(doc, 3, "Fire", ActionType::Button, &error));
    CHECK(addInputAction(doc, 0, "Fire", ActionType::Button, &error));
    CHECK(doc["contexts"][0]["actions"].size() == 8);
}

TEST_CASE("bindings can be added and removed and every preset validates") {
    std::string error;
    InputJson doc = parseInputConfig(defaultInputConfigText(), &error);
    for (ActionType type : {ActionType::Button, ActionType::Axis1D, ActionType::Axis2D}) {
        const std::string name = std::string("Test") + inputActionTypeName(type);
        REQUIRE(addInputAction(doc, 0, name, type, &error));
        const size_t index = doc["contexts"][0]["actions"].size() - 1;
        for (const InputBindingPreset &preset : inputBindingPresets(type)) {
            CHECK(addInputBinding(doc, 0, index, preset.binding));
        }
        CHECK_MESSAGE(validateInputConfig(doc, &error), error);
    }
    const size_t before = doc["contexts"][0]["actions"][0]["bindings"].size();
    CHECK(removeInputBinding(doc, 0, 0, 0));
    CHECK(doc["contexts"][0]["actions"][0]["bindings"].size() == before - 1);
    CHECK(!removeInputBinding(doc, 0, 0, 99));
    CHECK(removeInputAction(doc, 0, 0));
    CHECK(!removeInputAction(doc, 0, 99));
    CHECK(doc["contexts"][0]["actions"][0]["name"] == "Look");
}

TEST_CASE("inputBindingSummary reads the common forms") {
    CHECK(inputBindingSummary({{"key", "Space"}}) == "key Space");
    CHECK(inputBindingSummary({{"gamepad", "South"}}) == "gamepad South");
    CHECK(inputBindingSummary({{"mouse", "delta"}, {"scale", 0.003}}).rfind("mouse delta x", 0) == 0);
    CHECK(inputActionType({{"type", "axis2d"}}) == ActionType::Axis2D);
}
