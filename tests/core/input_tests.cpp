#include "stok/platform/input.hpp"

#include <doctest/doctest.h>

#include <cmath>
#include <set>
#include <string>

namespace {

using namespace stok;

InputEvent keyDown(Key key) { InputEvent e; e.type = InputEventType::KeyDown; e.key = key; return e; }
InputEvent keyUp(Key key) { InputEvent e; e.type = InputEventType::KeyUp; e.key = key; return e; }
InputEvent mouseDown(MouseButton b) { InputEvent e; e.type = InputEventType::MouseButtonDown; e.mouseButton = b; return e; }
InputEvent mouseUp(MouseButton b) { InputEvent e; e.type = InputEventType::MouseButtonUp; e.mouseButton = b; return e; }
InputEvent mouseMove(float dx, float dy) { InputEvent e; e.type = InputEventType::MouseMove; e.dx = dx; e.dy = dy; return e; }
InputEvent wheel(float dx, float dy) { InputEvent e; e.type = InputEventType::MouseWheel; e.dx = dx; e.dy = dy; return e; }
InputEvent padConnected(int pad) { InputEvent e; e.type = InputEventType::GamepadConnected; e.gamepad = pad; return e; }
InputEvent padDisconnected(int pad) { InputEvent e; e.type = InputEventType::GamepadDisconnected; e.gamepad = pad; return e; }
InputEvent padAxis(int pad, GamepadAxis axis, float value) { InputEvent e; e.type = InputEventType::GamepadAxis; e.gamepad = pad; e.gamepadAxis = axis; e.value = value; return e; }
InputEvent padDown(int pad, GamepadButton b) { InputEvent e; e.type = InputEventType::GamepadButtonDown; e.gamepad = pad; e.gamepadButton = b; return e; }
InputEvent padUp(int pad, GamepadButton b) { InputEvent e; e.type = InputEventType::GamepadButtonUp; e.gamepad = pad; e.gamepadButton = b; return e; }
InputEvent focusLost() { InputEvent e; e.type = InputEventType::FocusLost; return e; }

} // namespace

TEST_CASE("Input: every key, button and axis has a unique name that parses back, case-insensitively") {
    CHECK(KEY_COUNT == 97);
    std::set<std::string> names;
    for (int i = 0; i < KEY_COUNT; ++i) {
        const Key key = static_cast<Key>(i);
        const std::string name = keyName(key);
        CAPTURE(name);
        CHECK_FALSE(name.empty());
        CHECK(name != "?");
        CHECK(names.insert(name).second); // unique
        Key parsed = Key::Count_;
        REQUIRE(parseKey(name, parsed));
        CHECK(parsed == key);
        std::string lower = name;
        for (char &c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        CHECK(parseKey(lower, parsed));
        CHECK(parsed == key);
    }
    Key key;
    CHECK_FALSE(parseKey("", key));
    CHECK_FALSE(parseKey("Wx", key));
    CHECK_FALSE(parseKey("W ", key));
    CHECK(parseKey("0", key));
    CHECK(key == Key::Digit0);
    CHECK(parseKey("leftshift", key));
    CHECK(key == Key::LeftShift);

    for (int i = 0; i < MOUSE_BUTTON_COUNT; ++i) {
        MouseButton parsed;
        CHECK(parseMouseButton(mouseButtonName(static_cast<MouseButton>(i)), parsed));
        CHECK(parsed == static_cast<MouseButton>(i));
    }
    for (int i = 0; i < GAMEPAD_BUTTON_COUNT; ++i) {
        GamepadButton parsed;
        CHECK(parseGamepadButton(gamepadButtonName(static_cast<GamepadButton>(i)), parsed));
        CHECK(parsed == static_cast<GamepadButton>(i));
    }
    for (int i = 0; i < GAMEPAD_AXIS_COUNT; ++i) {
        GamepadAxis parsed;
        CHECK(parseGamepadAxis(gamepadAxisName(static_cast<GamepadAxis>(i)), parsed));
        CHECK(parsed == static_cast<GamepadAxis>(i));
    }
    MouseButton button;
    CHECK_FALSE(parseMouseButton("Fourth", button));
    CHECK(parseMouseButton("x2", button));
    CHECK(button == MouseButton::X2);

    std::set<std::string> eventNames;
    for (const auto type : {InputEventType::KeyDown, InputEventType::KeyUp, InputEventType::MouseButtonDown, InputEventType::MouseButtonUp,
                            InputEventType::MouseMove, InputEventType::MouseWheel, InputEventType::GamepadConnected,
                            InputEventType::GamepadDisconnected, InputEventType::GamepadAxis, InputEventType::GamepadButtonDown,
                            InputEventType::GamepadButtonUp, InputEventType::FocusLost}) {
        CHECK(eventNames.insert(inputEventTypeName(type)).second);
    }
}

TEST_CASE("Input: a key is down, pressed and released with the right timing") {
    InputState input;
    CHECK_FALSE(input.down(Key::W));

    input.apply(keyDown(Key::W));
    CHECK(input.down(Key::W));
    CHECK(input.pressed(Key::W));
    CHECK_FALSE(input.released(Key::W));
    CHECK_FALSE(input.down(Key::S)); // other keys are untouched

    input.endFrame(); // next frame: still held, no longer "just pressed"
    CHECK(input.down(Key::W));
    CHECK_FALSE(input.pressed(Key::W));

    input.apply(keyUp(Key::W));
    CHECK_FALSE(input.down(Key::W));
    CHECK(input.released(Key::W));
    CHECK_FALSE(input.pressed(Key::W));

    input.endFrame();
    CHECK_FALSE(input.released(Key::W));
    CHECK(input.eventsApplied() == 2);
}

TEST_CASE("Input: key repeat and releases of keys that are up are ignored") {
    InputState input;
    input.apply(keyDown(Key::Space));
    input.endFrame();
    input.consumeForTick();
    input.apply(keyDown(Key::Space)); // the OS repeating the held key
    input.apply(keyDown(Key::Space));
    CHECK(input.down(Key::Space));
    CHECK_FALSE(input.pressed(Key::Space)); // not a new press
    CHECK_FALSE(input.consumeForTick().pressed(Key::Space));

    input.apply(keyUp(Key::A)); // A was never down
    CHECK_FALSE(input.released(Key::A));
    CHECK_FALSE(input.consumeForTick().released(Key::A));
}

TEST_CASE("Input: a press and release between two ticks is not lost") {
    InputState input;
    input.apply(keyDown(Key::E));
    input.apply(keyUp(Key::E)); // the whole press happened between two ticks
    CHECK_FALSE(input.down(Key::E));

    const TickInput tick = input.consumeForTick();
    CHECK(tick.pressed(Key::E));  // the tick still sees that E was pressed...
    CHECK(tick.released(Key::E)); // ...and released
    CHECK_FALSE(input.down(Key::E));

    const TickInput next = input.consumeForTick(); // and only once
    CHECK_FALSE(next.pressed(Key::E));
    CHECK_FALSE(next.released(Key::E));
    CHECK_FALSE(next.any());
}

TEST_CASE("Input: tick edges survive frames without a tick and are consumed by the first tick only") {
    InputState input;
    input.apply(keyDown(Key::F));
    input.endFrame(); // frame 1 ran no tick
    input.apply(mouseDown(MouseButton::Right));
    input.endFrame(); // frame 2 ran none either
    CHECK_FALSE(input.pressed(Key::F)); // the per-frame view forgot it...

    const TickInput first = input.consumeForTick(); // ...the tick view did not
    CHECK(first.pressed(Key::F));
    CHECK(first.pressed(MouseButton::Right));
    CHECK(first.any());

    const TickInput second = input.consumeForTick(); // a second tick in the same frame sees no edge
    CHECK_FALSE(second.pressed(Key::F));
    CHECK_FALSE(second.any());
    CHECK(input.down(Key::F)); // but the key is of course still held
}

TEST_CASE("Input: press, release and press again before a tick shows both edges and the final state") {
    InputState input;
    input.apply(keyDown(Key::Q));
    input.apply(keyUp(Key::Q));
    input.apply(keyDown(Key::Q));
    CHECK(input.down(Key::Q));
    const TickInput tick = input.consumeForTick();
    CHECK(tick.pressed(Key::Q));
    CHECK(tick.released(Key::Q));
}

TEST_CASE("Input: mouse buttons work like keys") {
    InputState input;
    input.apply(mouseDown(MouseButton::Left));
    CHECK(input.down(MouseButton::Left));
    CHECK(input.pressed(MouseButton::Left));
    CHECK_FALSE(input.down(MouseButton::Right));
    input.apply(mouseDown(MouseButton::Left)); // repeat: ignored
    input.apply(mouseUp(MouseButton::Left));
    input.apply(mouseUp(MouseButton::Left));   // already up: ignored
    CHECK(input.released(MouseButton::Left));
    const TickInput tick = input.consumeForTick();
    CHECK(tick.pressed(MouseButton::Left));
    CHECK(tick.released(MouseButton::Left));
    input.endFrame();
    CHECK_FALSE(input.pressed(MouseButton::Left));
}

TEST_CASE("Input: mouse motion adds up within a frame, resets with endFrame, and the position persists") {
    InputState input;
    input.apply(mouseMove(5, -2));
    input.apply(mouseMove(3, 4));
    input.apply(mouseMove(-1, 0.5f));
    CHECK(input.mouseDeltaX() == doctest::Approx(7.0f));
    CHECK(input.mouseDeltaY() == doctest::Approx(2.5f));

    InputEvent withPosition = mouseMove(1, 1);
    withPosition.hasPosition = true;
    withPosition.x = 640;
    withPosition.y = 360;
    input.apply(withPosition);
    CHECK(input.mouseX() == 640);
    CHECK(input.mouseY() == 360);

    input.apply(wheel(0, 1));
    input.apply(wheel(0, 2));
    input.apply(wheel(-1, 0));
    CHECK(input.wheelY() == 3);
    CHECK(input.wheelX() == -1);

    input.endFrame();
    CHECK(input.mouseDeltaX() == 0);
    CHECK(input.mouseDeltaY() == 0);
    CHECK(input.wheelX() == 0);
    CHECK(input.wheelY() == 0);
    CHECK(input.mouseX() == 640); // the pointer is where it was

    input.apply(mouseMove(2, 2)); // a move without a position leaves the position alone
    CHECK(input.mouseX() == 640);
}

TEST_CASE("Input: motion that arrives while frames are skipped is not lost") {
    // A minimized window skips whole iterations: they pump events but never call endFrame()
    InputState input;
    input.apply(mouseMove(10, 0)); // skipped iteration 1
    input.apply(keyDown(Key::W));
    input.apply(mouseMove(5, 0));  // skipped iteration 2
    input.apply(keyUp(Key::W));
    CHECK(input.mouseDeltaX() == 15);
    CHECK(input.pressed(Key::W));
    CHECK(input.released(Key::W)); // the next rendered frame sees all of it
}

TEST_CASE("Input: gamepads need to be connected, and slots are independent") {
    InputState input;
    CHECK(input.connectedGamepads() == 0);
    input.apply(padDown(0, GamepadButton::South)); // not connected yet: ignored
    input.apply(padAxis(0, GamepadAxis::LeftX, 1.0f));
    CHECK_FALSE(input.down(0, GamepadButton::South));
    CHECK(input.rawAxis(0, GamepadAxis::LeftX) == 0.0f);

    input.apply(padConnected(0));
    input.apply(padConnected(2));
    CHECK(input.gamepadConnected(0));
    CHECK_FALSE(input.gamepadConnected(1));
    CHECK(input.gamepadConnected(2));
    CHECK(input.connectedGamepads() == 2);

    input.apply(padDown(0, GamepadButton::South));
    input.apply(padDown(2, GamepadButton::North));
    CHECK(input.down(0, GamepadButton::South));
    CHECK_FALSE(input.down(0, GamepadButton::North));
    CHECK(input.down(2, GamepadButton::North));
    CHECK(input.pressed(0, GamepadButton::South));

    const TickInput tick = input.consumeForTick();
    CHECK(tick.gamepadButtonPressed(0, GamepadButton::South));
    CHECK(tick.gamepadButtonPressed(2, GamepadButton::North));
    CHECK_FALSE(tick.gamepadButtonPressed(1, GamepadButton::South));

    input.apply(padUp(0, GamepadButton::South));
    CHECK(input.released(0, GamepadButton::South));
    CHECK(input.consumeForTick().gamepadButtonReleased(0, GamepadButton::South));

    // invalid slots and queries are harmless
    input.apply(padConnected(-1));
    input.apply(padConnected(MAX_GAMEPADS));
    CHECK(input.connectedGamepads() == 2);
    CHECK_FALSE(input.gamepadConnected(-1));
    CHECK_FALSE(input.gamepadConnected(99));
    CHECK_FALSE(input.down(99, GamepadButton::South));
    CHECK(input.rawAxis(-3, GamepadAxis::LeftX) == 0.0f);
    CHECK(input.leftStick(99).x == 0.0f);
}

TEST_CASE("Input: stick dead zone is radial, exactly zero inside, rescaled outside, and keeps the direction") {
    InputState input;
    input.apply(padConnected(0));
    input.setGamepadDeadzones(0.2f, 0.05f);

    auto stick = [&](float x, float y) {
        input.apply(padAxis(0, GamepadAxis::LeftX, x));
        input.apply(padAxis(0, GamepadAxis::LeftY, y));
        return input.leftStick(0);
    };

    StickValue v = stick(0.1f, 0.1f); // magnitude 0.141: inside
    CHECK(v.x == 0.0f);
    CHECK(v.y == 0.0f);
    v = stick(0.2f, 0.0f); // exactly on the rim: still zero
    CHECK(v.x == 0.0f);

    v = stick(0.6f, 0.0f); // (0.6 - 0.2) / (1 - 0.2) = 0.5
    CHECK(v.x == doctest::Approx(0.5f));
    CHECK(v.y == 0.0f);

    v = stick(1.0f, 0.0f); // full deflection still reaches 1
    CHECK(v.x == doctest::Approx(1.0f));

    v = stick(-0.6f, 0.0f);
    CHECK(v.x == doctest::Approx(-0.5f)); // and negative values mirror

    v = stick(0.6f, 0.6f); // diagonal: magnitude 0.849, the direction (1,1)/sqrt2 is kept
    CHECK(v.x == doctest::Approx(v.y));
    CHECK(std::sqrt(v.x * v.x + v.y * v.y) == doctest::Approx((0.8485281f - 0.2f) / 0.8f));

    v = stick(1.0f, 1.0f); // a square gate's corner has magnitude 1.41 but must not exceed 1
    CHECK(std::sqrt(v.x * v.x + v.y * v.y) == doctest::Approx(1.0f));

    input.setGamepadDeadzones(0.0f, 0.0f); // no dead zone: values pass through
    v = stick(0.03f, -0.04f);
    CHECK(v.x == doctest::Approx(0.03f));
    CHECK(v.y == doctest::Approx(-0.04f));
}

TEST_CASE("Input: the right stick uses the same dead zone, and raw values stay available") {
    InputState input;
    input.apply(padConnected(1));
    input.setGamepadDeadzones(0.5f, 0.0f);
    input.apply(padAxis(1, GamepadAxis::RightX, 0.4f));
    input.apply(padAxis(1, GamepadAxis::RightY, 0.0f));
    CHECK(input.rightStick(1).x == 0.0f);          // inside the 0.5 dead zone
    CHECK(input.rawAxis(1, GamepadAxis::RightX) == 0.4f); // but the device did report 0.4
    input.apply(padAxis(1, GamepadAxis::RightX, 0.75f));
    CHECK(input.rightStick(1).x == doctest::Approx(0.5f)); // (0.75-0.5)/0.5
    CHECK(input.leftStick(1).x == 0.0f);                    // the left stick was never touched
}

TEST_CASE("Input: triggers have their own dead zone and cannot go negative") {
    InputState input;
    input.apply(padConnected(0));
    input.setGamepadDeadzones(0.15f, 0.2f);
    input.apply(padAxis(0, GamepadAxis::LeftTrigger, 0.1f));
    CHECK(input.leftTrigger(0) == 0.0f);
    input.apply(padAxis(0, GamepadAxis::LeftTrigger, 0.6f));
    CHECK(input.leftTrigger(0) == doctest::Approx(0.5f)); // (0.6-0.2)/0.8
    input.apply(padAxis(0, GamepadAxis::LeftTrigger, 1.0f));
    CHECK(input.leftTrigger(0) == doctest::Approx(1.0f));
    input.apply(padAxis(0, GamepadAxis::RightTrigger, -0.5f)); // a trigger below 0 is clamped to 0
    CHECK(input.rawAxis(0, GamepadAxis::RightTrigger) == 0.0f);
    CHECK(input.rightTrigger(0) == 0.0f);
    input.apply(padAxis(0, GamepadAxis::LeftX, 5.0f)); // and a stick above 1 is clamped to 1
    CHECK(input.rawAxis(0, GamepadAxis::LeftX) == 1.0f);
    input.apply(padAxis(0, GamepadAxis::LeftX, -5.0f));
    CHECK(input.rawAxis(0, GamepadAxis::LeftX) == -1.0f);
}

TEST_CASE("Input: dead zones are clamped to a sensible range") {
    InputState input;
    input.setGamepadDeadzones(-1.0f, 7.0f);
    CHECK(input.stickDeadzone() == 0.0f);
    CHECK(input.triggerDeadzone() == doctest::Approx(0.95f));
    input.setGamepadDeadzones(0.3f, 0.1f);
    CHECK(input.stickDeadzone() == doctest::Approx(0.3f));
    CHECK(input.triggerDeadzone() == doctest::Approx(0.1f));
}

TEST_CASE("Input: disconnecting a gamepad releases what it held and zeroes it; reconnecting starts clean") {
    InputState input;
    input.apply(padConnected(0));
    input.apply(padDown(0, GamepadButton::West));
    input.apply(padAxis(0, GamepadAxis::LeftX, 0.9f));
    input.endFrame();
    input.consumeForTick();

    input.apply(padDisconnected(0));
    CHECK_FALSE(input.gamepadConnected(0));
    CHECK_FALSE(input.down(0, GamepadButton::West));
    CHECK(input.released(0, GamepadButton::West));
    CHECK(input.rawAxis(0, GamepadAxis::LeftX) == 0.0f);
    CHECK(input.consumeForTick().gamepadButtonReleased(0, GamepadButton::West)); // the simulation learns of it too

    input.apply(padConnected(0));
    CHECK(input.gamepadConnected(0));
    CHECK_FALSE(input.down(0, GamepadButton::West));
    CHECK(input.rawAxis(0, GamepadAxis::LeftX) == 0.0f);
    input.apply(padDisconnected(3)); // a pad that was never there
    CHECK(input.connectedGamepads() == 1);
}

TEST_CASE("Input: losing the focus releases everything that is held, so no key stays stuck") {
    InputState input;
    input.apply(padConnected(0));
    input.apply(keyDown(Key::W));
    input.apply(keyDown(Key::LeftShift));
    input.apply(mouseDown(MouseButton::Left));
    input.apply(padDown(0, GamepadButton::South));
    input.endFrame();
    input.consumeForTick();
    input.apply(mouseMove(4, 4));

    input.apply(focusLost());
    CHECK_FALSE(input.down(Key::W));
    CHECK_FALSE(input.down(Key::LeftShift));
    CHECK_FALSE(input.down(MouseButton::Left));
    CHECK_FALSE(input.down(0, GamepadButton::South));
    CHECK(input.released(Key::W));
    CHECK(input.released(MouseButton::Left));
    CHECK(input.mouseDeltaX() == 4); // motion is not an "held" thing and stays

    const TickInput tick = input.consumeForTick();
    CHECK(tick.released(Key::W));
    CHECK(tick.released(Key::LeftShift));
    CHECK(tick.released(MouseButton::Left));
    CHECK(tick.gamepadButtonReleased(0, GamepadButton::South));
    CHECK(input.gamepadConnected(0)); // the pad is still there

    input.apply(focusLost()); // nothing is held any more: no further edges
    CHECK_FALSE(input.consumeForTick().any());
}

TEST_CASE("Input: an event of the wrong kind of field does not disturb unrelated state") {
    InputState input;
    input.apply(keyDown(Key::A));
    InputEvent odd;
    odd.type = InputEventType::KeyDown;
    odd.key = Key::Count_; // out of range
    input.apply(odd);
    odd.type = InputEventType::MouseButtonDown;
    odd.mouseButton = MouseButton::Count_;
    input.apply(odd);
    CHECK(input.down(Key::A));
    CHECK(input.consumeForTick().keysPressed.count() == 1);
}
