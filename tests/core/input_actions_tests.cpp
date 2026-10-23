#include "stok/platform/input_actions.hpp"
#include "stok/platform/input_script.hpp"

#include <doctest/doctest.h>

#include <cmath>
#include <string>

namespace {

using namespace stok;

const char *CONFIG = R"({
  "version": 1,
  "contexts": [
    { "name": "gameplay", "priority": 0, "actions": [
      { "name": "Jump", "type": "button", "bindings": [ { "key": "Space" }, { "gamepad": "South" } ] },
      { "name": "Fire", "type": "button", "bindings": [ { "mouse": "Left" } ] },
      { "name": "Move", "type": "axis2d", "bindings": [
          { "keys": { "up": "W", "down": "S", "left": "A", "right": "D" } }, { "stick": "Left" } ] },
      { "name": "Look", "type": "axis2d", "clamp": false, "bindings": [ { "mouse": "delta", "scale": 0.5, "invert_y": true } ] },
      { "name": "Zoom", "type": "axis1d", "bindings": [ { "keys": { "negative": "Q", "positive": "E" } }, { "wheel": "y", "scale": 0.5 }, { "trigger": "Right" } ] }
    ] },
    { "name": "menu", "priority": 10, "blocking": true, "enabled": false, "actions": [
      { "name": "Confirm", "type": "button", "bindings": [ { "key": "Enter" }, { "key": "Space" } ] }
    ] }
  ] })";

ActionMap loadConfig(const char *json = CONFIG) {
    std::string error;
    auto map = ActionMap::parse(json, "test.json", &error);
    REQUIRE_MESSAGE(map.has_value(), error);
    return std::move(*map);
}

std::string errorOf(const std::string &json) {
    std::string error;
    const auto map = ActionMap::parse(json, "test.json", &error);
    return map ? std::string() : error;
}

bool contains(const std::string &text, const std::string &part) { return text.find(part) != std::string::npos; }

// Plays an input script frame by frame the way the player does: apply the frame's events, update, let `check` look, endFrame.
template <typename Check> void play(const std::string &scriptJson, ActionState &actions, InputState &input, int frames, Check check) {
    std::string error;
    const auto script = InputScript::parse(scriptJson, "script.json", &error);
    REQUIRE_MESSAGE(script.has_value(), error);
    for (int frame = 0; frame < frames; ++frame) {
        for (const ScriptedEvent &e : script->eventsFor(frame)) {
            input.apply(e.event);
        }
        actions.update(input);
        check(frame);
        input.endFrame();
    }
}

} // namespace

TEST_CASE("Actions: a scripted press gives pressed, down and released on the right frames") {
    const ActionMap map = loadConfig();
    ActionState actions(map);
    InputState input;
    play(R"({"events":[{"frame":1,"type":"key_down","key":"Space"},{"frame":4,"type":"key_up","key":"Space"}]})", actions, input, 6, [&](int f) {
        CAPTURE(f);
        CHECK(actions.pressed("Jump") == (f == 1));
        CHECK(actions.down("Jump") == (f >= 1 && f <= 3));
        CHECK(actions.released("Jump") == (f == 4));
        CHECK(actions.value("Jump") == ((f >= 1 && f <= 3) ? 1.0f : 0.0f));
        CHECK_FALSE(actions.down("Fire"));
    });
    CHECK(actions.stats().buttonPresses == 1);
}

TEST_CASE("Actions: two bindings of one action share one press") {
    const ActionMap map = loadConfig();
    ActionState actions(map);
    InputState input;
    // the pad button goes down while Space is held: no second press edge; the action stays down until BOTH are up
    play(R"({"events":[
        {"frame":0,"type":"gamepad_connected","pad":0},
        {"frame":1,"type":"key_down","key":"Space"},
        {"frame":3,"type":"gamepad_down","pad":0,"button":"South"},
        {"frame":4,"type":"key_up","key":"Space"},
        {"frame":6,"type":"gamepad_up","pad":0,"button":"South"}]})",
         actions, input, 8, [&](int f) {
             CAPTURE(f);
             CHECK(actions.pressed("Jump") == (f == 1));
             CHECK(actions.down("Jump") == (f >= 1 && f <= 5));
             CHECK(actions.released("Jump") == (f == 6));
         });
}

TEST_CASE("Actions: a tap inside one frame is still pressed and released") {
    const ActionMap map = loadConfig();
    ActionState actions(map);
    InputState input;
    input.apply(InputEvent{InputEventType::KeyDown, Key::Space});
    input.apply(InputEvent{InputEventType::KeyUp, Key::Space});
    actions.update(input);
    CHECK(actions.pressed("Jump"));
    CHECK(actions.released("Jump"));
    CHECK_FALSE(actions.down("Jump"));
}

TEST_CASE("Actions: keys make a clamped 2D axis and diagonals keep their direction") {
    const ActionMap map = loadConfig();
    ActionState actions(map);
    InputState input;
    play(R"({"events":[
        {"frame":1,"type":"key_down","key":"W"},
        {"frame":2,"type":"key_down","key":"D"},
        {"frame":3,"type":"key_down","key":"S"},
        {"frame":4,"type":"key_up","key":"W"},{"frame":4,"type":"key_up","key":"S"},{"frame":4,"type":"key_up","key":"D"}]})",
         actions, input, 5, [&](int f) {
             CAPTURE(f);
             const StickValue m = actions.vec2("Move");
             const float r = std::sqrt(0.5f);
             switch (f) {
             case 0: CHECK(m.x == 0.0f); CHECK(m.y == 0.0f); break;
             case 1: CHECK(m.x == 0.0f); CHECK(m.y == 1.0f); break;
             case 2: CHECK(m.x == doctest::Approx(r)); CHECK(m.y == doctest::Approx(r)); break;
             case 3: CHECK(m.x == 1.0f); CHECK(m.y == 0.0f); break; // up and down cancel
             default: CHECK(m.x == 0.0f); CHECK(m.y == 0.0f); break;
             }
         });
}

TEST_CASE("Actions: a stick and keys add up and the sum is clamped") {
    const ActionMap map = loadConfig();
    ActionState actions(map);
    InputState input;
    play(R"({"events":[
        {"frame":0,"type":"gamepad_connected","pad":0},
        {"frame":1,"type":"gamepad_axis","pad":0,"axis":"LeftX","value":1.0},
        {"frame":2,"type":"key_down","key":"D"},
        {"frame":3,"type":"gamepad_axis","pad":0,"axis":"LeftX","value":0.0},
        {"frame":3,"type":"gamepad_axis","pad":0,"axis":"LeftY","value":0.05}]})",
         actions, input, 4, [&](int f) {
             CAPTURE(f);
             const StickValue m = actions.vec2("Move");
             if (f == 1) {
                 CHECK(m.x == doctest::Approx(1.0f));
             } else if (f == 2) {
                 CHECK(m.x == doctest::Approx(1.0f)); // 1 + 1 clamped
             } else if (f == 3) {
                 CHECK(m.x == doctest::Approx(1.0f)); // the key alone
                 CHECK(m.y == 0.0f);                  // inside the stick dead zone
             }
         });
}

TEST_CASE("Actions: mouse motion is scaled, inverted on y and not clamped when clamp is off") {
    const ActionMap map = loadConfig();
    ActionState actions(map);
    InputState input;
    play(R"({"events":[{"frame":1,"type":"mouse_move","dx":40,"dy":10},{"frame":1,"type":"mouse_move","dx":20,"dy":-2}]})", actions, input, 3, [&](int f) {
        CAPTURE(f);
        const StickValue look = actions.vec2("Look");
        CHECK(look.x == doctest::Approx(f == 1 ? 30.0f : 0.0f));
        CHECK(look.y == doctest::Approx(f == 1 ? -4.0f : 0.0f));
    });
}

TEST_CASE("Actions: a 1D axis adds keys, wheel and trigger") {
    const ActionMap map = loadConfig();
    ActionState actions(map);
    InputState input;
    play(R"({"events":[
        {"frame":0,"type":"gamepad_connected","pad":0},
        {"frame":1,"type":"key_down","key":"Q"},
        {"frame":2,"type":"key_up","key":"Q"},{"frame":2,"type":"mouse_wheel","dx":0,"dy":1},
        {"frame":3,"type":"gamepad_axis","pad":0,"axis":"RightTrigger","value":1.0},
        {"frame":4,"type":"key_down","key":"E"}]})",
         actions, input, 5, [&](int f) {
             CAPTURE(f);
             const float expected[] = {0.0f, -1.0f, 0.5f, 1.0f, 1.0f};
             CHECK(actions.value("Zoom") == doctest::Approx(expected[f]));
         });
}

TEST_CASE("Actions: a blocking context hides the lower ones and gives them back") {
    const ActionMap map = loadConfig();
    ActionState actions(map);
    InputState input;
    CHECK_FALSE(actions.contextEnabled("menu"));
    // Space is bound in both contexts. Frame 2 opens the menu, frame 5 closes it again.
    play(R"({"events":[
        {"frame":0,"type":"key_down","key":"Space"},
        {"frame":1,"type":"key_down","key":"W"},
        {"frame":6,"type":"key_up","key":"Space"}]})",
         actions, input, 8, [&](int f) {
             CAPTURE(f);
             if (f == 2) {
                 CHECK(actions.setContextEnabled("menu", true));
                 actions.update(input); // re-evaluate with the menu open
             }
             if (f == 5) {
                 CHECK(actions.setContextEnabled("menu", false));
                 actions.update(input);
             }
             if (f >= 2 && f <= 4) {
                 CHECK_FALSE(actions.down("Jump"));        // taken away; held Space is "released" on the frame it goes
                 CHECK(actions.vec2("Move").y == 0.0f);
                 CHECK(actions.down("Confirm"));
             } else {
                 CHECK_FALSE(actions.down("Confirm"));
             }
             if (f >= 5 && f <= 5) {
                 CHECK(actions.down("Jump")); // given back while Space is still held
                 CHECK(actions.vec2("Move").y == 1.0f);
             }
         });
    CHECK_FALSE(actions.setContextEnabled("nope", true));
    CHECK(actions.stats().contextChanges == 2);
    CHECK(actions.stats().blockedActions > 0);
}

TEST_CASE("Actions: a press during the menu does not leak to the game when it closes") {
    const ActionMap map = loadConfig();
    ActionState actions(map);
    InputState input;
    actions.setContextEnabled("menu", true);
    play(R"({"events":[{"frame":0,"type":"key_down","key":"Space"},{"frame":1,"type":"key_up","key":"Space"}]})", actions, input, 3, [&](int f) {
        CAPTURE(f);
        CHECK_FALSE(actions.pressed("Jump"));
        CHECK(actions.pressed("Confirm") == (f == 0));
    });
}

TEST_CASE("Actions: per-tick edges see a tap between two ticks") {
    const ActionMap map = loadConfig();
    ActionState actions(map);
    InputState input;
    input.apply(InputEvent{InputEventType::KeyDown, Key::Space});
    input.apply(InputEvent{InputEventType::KeyUp, Key::Space});
    actions.update(input);
    const TickInput tick = input.consumeForTick();
    CHECK(actions.tickPressed("Jump", tick));
    CHECK(actions.tickReleased("Jump", tick));
    CHECK_FALSE(actions.tickPressed("Fire", tick));
    CHECK_FALSE(actions.tickPressed("Move", tick)); // not a button
    CHECK_FALSE(actions.tickPressed("Confirm", tick)); // its context is off
    CHECK_FALSE(actions.tickPressed("Jump", input.consumeForTick())); // consumed
}

TEST_CASE("Actions: unknown names read as released and zero") {
    const ActionMap map = loadConfig();
    ActionState actions(map);
    InputState input;
    actions.update(input);
    CHECK(map.find("Nope") == NO_ACTION);
    CHECK_FALSE(actions.down("Nope"));
    CHECK(actions.value("Nope") == 0.0f);
    CHECK(actions.vec2("Nope").x == 0.0f);
    CHECK_FALSE(actions.down(NO_ACTION));
    CHECK(map.actions().size() == 6);
    CHECK(map.evaluationOrder().front() == map.findContext("menu"));
}

TEST_CASE("Actions: a bad config is rejected whole and the error says where") {
    CHECK(errorOf("{") == "test.json: not valid JSON");
    CHECK(contains(errorOf(R"({"contexts": 3})"), "\"contexts\" must be an array"));
    CHECK(contains(errorOf(R"({"version": 2, "contexts": []})"), "unsupported version 2"));
    CHECK(contains(errorOf(R"({"contexts":[{"name":"a","actions":[{"name":"X","type":"jump","bindings":[]}]}]})"), "unknown type \"jump\""));
    CHECK(contains(errorOf(R"({"contexts":[{"name":"a","actions":[{"name":"X","type":"button","bindings":[{"key":"Banana"}]}]}]})"),
                   "context \"a\", action \"X\", binding 0: unknown key \"Banana\""));
    CHECK(contains(errorOf(R"({"contexts":[{"name":"a","actions":[{"name":"X","type":"button","bindings":[{"stick":"Left"}]}]}]})"), "not valid for button"));
    CHECK(contains(errorOf(R"({"contexts":[{"name":"a","actions":[{"name":"X","type":"axis2d","bindings":[{"key":"A"}]}]}]})"), "not valid for axis2d"));
    CHECK(contains(errorOf(R"({"contexts":[{"name":"a","actions":[{"name":"X","type":"axis1d","bindings":[{"keys":{"up":"W"}}]}]}]})"), "unknown direction \"up\""));
    CHECK(contains(errorOf(R"({"contexts":[{"name":"a","actions":[{"name":"X","type":"axis1d","bindings":[{"keys":{}}]}]}]})"), "at least one direction"));
    CHECK(contains(errorOf(R"({"contexts":[{"name":"a","actions":[{"name":"X","type":"axis1d","bindings":[{"trigger":"Middle"}]}]}]})"), "\"Left\" or \"Right\""));
    CHECK(contains(errorOf(R"({"contexts":[{"name":"a","actions":[{"name":"X","type":"axis1d","bindings":[{"wheel":"z"}]}]}]})"), "must be \"x\" or \"y\""));
    CHECK(contains(errorOf(R"({"contexts":[{"name":"a","actions":[{"name":"X","type":"button","bindings":[{}]}]}]})"), "no binding form"));
    CHECK(contains(errorOf(R"({"contexts":[{"name":"a","actions":[{"name":"X","type":"button","bindings":[{"key":"A","scale":2}]}]}]})"), "no \"scale\""));
    CHECK(contains(errorOf(R"({"contexts":[{"name":"a","actions":[{"name":"X","type":"button","bindings":[]},{"name":"X","type":"button","bindings":[]}]}]})"),
                   "defined twice"));
    CHECK(contains(errorOf(R"({"contexts":[{"name":"a","actions":[]},{"name":"a","actions":[]}]})"), "context \"a\": defined twice"));
    CHECK(contains(errorOf(R"({"contexts":[{"name":"a"}]})"), "\"actions\" must be an array"));
    CHECK(errorOf(R"({"contexts":[]})").empty()); // an empty map is fine
}

TEST_CASE("Actions: load names the file when it is missing") {
    std::string error;
    CHECK_FALSE(ActionMap::load("does/not/exist.json", &error).has_value());
    CHECK(contains(error, "exist.json"));
}

TEST_CASE("Actions: rebinding replaces the primary binding, keeps the gamepad one and a press follows the new key") {
    ActionMap map = loadConfig();
    CHECK(map.primaryBindingName("Jump") == "Space");
    std::string error;
    ActionBinding g;
    g.kind = ActionBinding::Kind::Key;
    g.key = Key::G;
    REQUIRE_MESSAGE(map.rebindButton("Jump", g, &error), error);
    CHECK(map.primaryBindingName("Jump") == "G");
    const ActionDef &jump = map.actions()[map.find("Jump")];
    REQUIRE(jump.bindings.size() == 2);
    CHECK(jump.bindings[1].kind == ActionBinding::Kind::GamepadButton);
    CHECK_FALSE(map.rebindButton("Move", g, &error)); // not a button
    CHECK_FALSE(map.rebindButton("Nope", g, &error));
    ActionBinding wrong;
    wrong.kind = ActionBinding::Kind::Wheel;
    CHECK_FALSE(map.rebindButton("Jump", wrong, &error)); // only a key or a mouse button
    CHECK(map.primaryBindingName("Jump") == "G");

    ActionState state(map);
    InputState input;
    input.apply({.type = InputEventType::KeyDown, .key = Key::Space});
    state.update(input);
    CHECK_FALSE(state.pressed(map.find("Jump"))); // the old key does nothing now
    input.endFrame();
    input.apply({.type = InputEventType::KeyDown, .key = Key::G});
    state.update(input);
    CHECK(state.pressed(map.find("Jump")));

    map.resetBindings();
    CHECK(map.primaryBindingName("Jump") == "Space");
    CHECK(map.overridesJson().find("Jump") == std::string::npos);
}

TEST_CASE("Actions: the overrides file holds only the changes and applying it is all or nothing") {
    ActionMap map = loadConfig();
    std::string error;
    ActionBinding mouse;
    mouse.kind = ActionBinding::Kind::MouseButton;
    mouse.mouseButton = MouseButton::Right;
    REQUIRE(map.rebindButton("Fire", mouse, &error));
    const std::string json = map.overridesJson();
    CHECK(contains(json, "Fire"));
    CHECK_FALSE(contains(json, "Jump"));

    ActionMap other = loadConfig();
    REQUIRE_MESSAGE(other.applyOverrides(json, "user://input.json", &error), error);
    CHECK(other.primaryBindingName("Fire") == "Mouse Right");

    ActionMap strict = loadConfig();
    CHECK_FALSE(strict.applyOverrides(R"({"version":1,"bindings":{"Jump":{"key":"G"},"Nope":{"key":"H"}}})", "user://input.json", &error));
    CHECK(contains(error, "user://input.json"));
    CHECK(strict.primaryBindingName("Jump") == "Space"); // the valid half was not applied either
    CHECK_FALSE(strict.applyOverrides("{not json", "user://input.json", &error));
    CHECK_FALSE(strict.applyOverrides(R"({"version":1,"bindings":{"Jump":{"key":"NoSuchKey"}}})", "user://input.json", &error));
}
