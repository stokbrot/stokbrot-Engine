#pragma once

#include "stok/core/export.hpp"

#include <array>
#include <bitset>
#include <cstdint>
#include <string>
#include <string_view>

// The input DEVICE layer: raw keyboard, mouse and gamepad state, per rendered frame and per
// fixed simulation tick. (The action layer, "Jump" instead of "Space", comes in Phase 7.)
//
// Everything that happens to a device becomes an InputEvent, whether it comes from SDL
// (Window::pollEvents(&input)) or from a script (`player --input-script`); InputState::apply()
// is the only way the state changes, so a scripted run exercises exactly the code a real run does.
//
// Two views of the same state:
//  * per frame: down(), pressed(), released(), mouse motion since the previous endFrame().
//    Camera and UI read this once per rendered frame (mouse look must NOT wait for a tick).
//  * per fixed tick: consumeForTick() returns every press/release edge since the previous call
//    and clears them. A key that goes down and up between two ticks is not lost: that tick sees
//    both edges (and down() is false). If a frame runs several ticks, only the first sees the
//    edges; if it runs none, they wait for the next frame's first tick.
//
// Conventions: keys are PHYSICAL keys (position on the keyboard, so WASD works on every layout);
// stick axes are -1..1 with right and UP positive (SDL has up negative; the SDL translation flips
// it); triggers are 0..1; mouse motion is in raw device counts (no OS pointer acceleration, see
// Window::setRelativeMouseMode). Not thread-safe: use it on the main thread.

namespace stok {

// name in scripts and logs (case-insensitive when parsing), SDL scancode token (private use)
#define STOK_KEY_LIST(KEY_ENTRY)                                                                                         \
    KEY_ENTRY(A, "A", A) KEY_ENTRY(B, "B", B) KEY_ENTRY(C, "C", C) KEY_ENTRY(D, "D", D) KEY_ENTRY(E, "E", E) KEY_ENTRY(F, "F", F) KEY_ENTRY(G, "G", G) KEY_ENTRY(H, "H", H)      \
    KEY_ENTRY(I, "I", I) KEY_ENTRY(J, "J", J) KEY_ENTRY(K, "K", K) KEY_ENTRY(L, "L", L) KEY_ENTRY(M, "M", M) KEY_ENTRY(N, "N", N) KEY_ENTRY(O, "O", O) KEY_ENTRY(P, "P", P)      \
    KEY_ENTRY(Q, "Q", Q) KEY_ENTRY(R, "R", R) KEY_ENTRY(S, "S", S) KEY_ENTRY(T, "T", T) KEY_ENTRY(U, "U", U) KEY_ENTRY(V, "V", V) KEY_ENTRY(W, "W", W) KEY_ENTRY(X, "X", X)      \
    KEY_ENTRY(Y, "Y", Y) KEY_ENTRY(Z, "Z", Z)                                                                                    \
    KEY_ENTRY(Digit0, "0", 0) KEY_ENTRY(Digit1, "1", 1) KEY_ENTRY(Digit2, "2", 2) KEY_ENTRY(Digit3, "3", 3) KEY_ENTRY(Digit4, "4", 4)                    \
    KEY_ENTRY(Digit5, "5", 5) KEY_ENTRY(Digit6, "6", 6) KEY_ENTRY(Digit7, "7", 7) KEY_ENTRY(Digit8, "8", 8) KEY_ENTRY(Digit9, "9", 9)                    \
    KEY_ENTRY(F1, "F1", F1) KEY_ENTRY(F2, "F2", F2) KEY_ENTRY(F3, "F3", F3) KEY_ENTRY(F4, "F4", F4) KEY_ENTRY(F5, "F5", F5) KEY_ENTRY(F6, "F6", F6)              \
    KEY_ENTRY(F7, "F7", F7) KEY_ENTRY(F8, "F8", F8) KEY_ENTRY(F9, "F9", F9) KEY_ENTRY(F10, "F10", F10) KEY_ENTRY(F11, "F11", F11) KEY_ENTRY(F12, "F12", F12)     \
    KEY_ENTRY(Up, "Up", UP) KEY_ENTRY(Down, "Down", DOWN) KEY_ENTRY(Left, "Left", LEFT) KEY_ENTRY(Right, "Right", RIGHT)                         \
    KEY_ENTRY(Space, "Space", SPACE) KEY_ENTRY(Enter, "Enter", RETURN) KEY_ENTRY(Escape, "Escape", ESCAPE) KEY_ENTRY(Tab, "Tab", TAB)            \
    KEY_ENTRY(Backspace, "Backspace", BACKSPACE) KEY_ENTRY(Delete, "Delete", DELETE) KEY_ENTRY(Insert, "Insert", INSERT)                 \
    KEY_ENTRY(Home, "Home", HOME) KEY_ENTRY(End, "End", END) KEY_ENTRY(PageUp, "PageUp", PAGEUP) KEY_ENTRY(PageDown, "PageDown", PAGEDOWN)       \
    KEY_ENTRY(LeftShift, "LeftShift", LSHIFT) KEY_ENTRY(RightShift, "RightShift", RSHIFT) KEY_ENTRY(LeftCtrl, "LeftCtrl", LCTRL)        \
    KEY_ENTRY(RightCtrl, "RightCtrl", RCTRL) KEY_ENTRY(LeftAlt, "LeftAlt", LALT) KEY_ENTRY(RightAlt, "RightAlt", RALT)                   \
    KEY_ENTRY(Grave, "Grave", GRAVE) KEY_ENTRY(Minus, "Minus", MINUS) KEY_ENTRY(Equals, "Equals", EQUALS)                                \
    KEY_ENTRY(LeftBracket, "LeftBracket", LEFTBRACKET) KEY_ENTRY(RightBracket, "RightBracket", RIGHTBRACKET)                     \
    KEY_ENTRY(Backslash, "Backslash", BACKSLASH) KEY_ENTRY(Semicolon, "Semicolon", SEMICOLON)                                    \
    KEY_ENTRY(Apostrophe, "Apostrophe", APOSTROPHE) KEY_ENTRY(Comma, "Comma", COMMA) KEY_ENTRY(Period, "Period", PERIOD)                 \
    KEY_ENTRY(Slash, "Slash", SLASH) KEY_ENTRY(CapsLock, "CapsLock", CAPSLOCK)                                                   \
    KEY_ENTRY(Keypad0, "Keypad0", KP_0) KEY_ENTRY(Keypad1, "Keypad1", KP_1) KEY_ENTRY(Keypad2, "Keypad2", KP_2)                          \
    KEY_ENTRY(Keypad3, "Keypad3", KP_3) KEY_ENTRY(Keypad4, "Keypad4", KP_4) KEY_ENTRY(Keypad5, "Keypad5", KP_5)                          \
    KEY_ENTRY(Keypad6, "Keypad6", KP_6) KEY_ENTRY(Keypad7, "Keypad7", KP_7) KEY_ENTRY(Keypad8, "Keypad8", KP_8)                          \
    KEY_ENTRY(Keypad9, "Keypad9", KP_9) KEY_ENTRY(KeypadEnter, "KeypadEnter", KP_ENTER) KEY_ENTRY(KeypadPlus, "KeypadPlus", KP_PLUS)    \
    KEY_ENTRY(KeypadMinus, "KeypadMinus", KP_MINUS) KEY_ENTRY(KeypadMultiply, "KeypadMultiply", KP_MULTIPLY)                     \
    KEY_ENTRY(KeypadDivide, "KeypadDivide", KP_DIVIDE) KEY_ENTRY(KeypadPeriod, "KeypadPeriod", KP_PERIOD)

enum class Key : uint8_t {
#define STOK_KEY_ENUM(id, name, sdl) id,
    STOK_KEY_LIST(STOK_KEY_ENUM)
#undef STOK_KEY_ENUM
    Count_
};
inline constexpr int KEY_COUNT = static_cast<int>(Key::Count_);

enum class MouseButton : uint8_t { Left, Middle, Right, X1, X2, Count_ };
inline constexpr int MOUSE_BUTTON_COUNT = static_cast<int>(MouseButton::Count_);

// Face buttons by position (South = Xbox A / PlayStation Cross), like SDL.
enum class GamepadButton : uint8_t {
    South, East, West, North, Back, Guide, Start, LeftStick, RightStick, LeftShoulder, RightShoulder,
    DpadUp, DpadDown, DpadLeft, DpadRight, Count_
};
inline constexpr int GAMEPAD_BUTTON_COUNT = static_cast<int>(GamepadButton::Count_);

enum class GamepadAxis : uint8_t { LeftX, LeftY, RightX, RightY, LeftTrigger, RightTrigger, Count_ };
inline constexpr int GAMEPAD_AXIS_COUNT = static_cast<int>(GamepadAxis::Count_);
inline constexpr int MAX_GAMEPADS = 4;

STOK_API const char *keyName(Key key);
STOK_API const char *mouseButtonName(MouseButton button);
STOK_API const char *gamepadButtonName(GamepadButton button);
STOK_API const char *gamepadAxisName(GamepadAxis axis);
// Names are case-insensitive; they return false if the name is unknown.
STOK_API bool parseKey(std::string_view name, Key &out);
STOK_API bool parseMouseButton(std::string_view name, MouseButton &out);
STOK_API bool parseGamepadButton(std::string_view name, GamepadButton &out);
STOK_API bool parseGamepadAxis(std::string_view name, GamepadAxis &out);

enum class InputEventType : uint8_t {
    KeyDown, KeyUp, MouseButtonDown, MouseButtonUp, MouseMove, MouseWheel,
    GamepadConnected, GamepadDisconnected, GamepadAxis, GamepadButtonDown, GamepadButtonUp,
    FocusLost // the window lost focus: everything that is held counts as released
};
STOK_API const char *inputEventTypeName(InputEventType type);

// Only the fields that belong to `type` are used.
struct InputEvent {
    InputEventType type = InputEventType::KeyDown;
    Key key = Key::A;                                   // KeyDown, KeyUp
    MouseButton mouseButton = MouseButton::Left;        // MouseButtonDown, MouseButtonUp
    int gamepad = 0;                                    // gamepad events: slot 0 .. MAX_GAMEPADS-1
    GamepadButton gamepadButton = GamepadButton::South; // GamepadButtonDown, GamepadButtonUp
    GamepadAxis gamepadAxis = GamepadAxis::LeftX;       // GamepadAxis
    float value = 0.0f;                                 // GamepadAxis: sticks -1..1 (right/up positive), triggers 0..1
    float dx = 0.0f, dy = 0.0f;                         // MouseMove: raw motion; MouseWheel: scroll (up positive)
    bool hasPosition = false;                           // MouseMove: x, y are the pointer position in the window
    float x = 0.0f, y = 0.0f;
};

struct StickValue {
    float x = 0.0f;
    float y = 0.0f;
};

// The edges since the previous consumeForTick().
struct STOK_API TickInput {
    std::bitset<KEY_COUNT> keysPressed, keysReleased;
    std::bitset<MOUSE_BUTTON_COUNT> mousePressed, mouseReleased;
    std::array<std::bitset<GAMEPAD_BUTTON_COUNT>, MAX_GAMEPADS> gamepadPressed, gamepadReleased;

    bool pressed(Key key) const { return keysPressed[static_cast<size_t>(key)]; }
    bool released(Key key) const { return keysReleased[static_cast<size_t>(key)]; }
    bool pressed(MouseButton button) const { return mousePressed[static_cast<size_t>(button)]; }
    bool released(MouseButton button) const { return mouseReleased[static_cast<size_t>(button)]; }
    bool gamepadButtonPressed(int pad, GamepadButton button) const { return gamepadPressed[static_cast<size_t>(pad)][static_cast<size_t>(button)]; }
    bool gamepadButtonReleased(int pad, GamepadButton button) const { return gamepadReleased[static_cast<size_t>(pad)][static_cast<size_t>(button)]; }
    bool any() const;
};

class STOK_API InputState {
  public:
    // The only way the state changes. Key and button presses of something that is already down
    // (OS key repeat) and releases of something that is up are ignored.
    void apply(const InputEvent &event);
    int64_t eventsApplied() const { return eventsApplied_; }

    // Call once per rendered frame, AFTER the frame has used the input: clears pressed()/released(),
    // the mouse motion and the wheel. Iterations that were skipped (a minimized window) do not
    // call it, so nothing that happened meanwhile is lost.
    void endFrame();

    // Task 6.1: the characters typed since the last endFrame(), UTF-8 (what a text field wants: layout, shift and IME already applied; keys
    // stay physical). Not an InputEvent: scripts and traces do not carry text. Only filled when the window was created with textInput.
    void appendText(std::string_view utf8) { text_.append(utf8); }
    const std::string &textInput() const { return text_; }

    // Edges for one fixed tick, see the top of this file.
    TickInput consumeForTick();

    // ---- keyboard and mouse
    bool down(Key key) const { return keysDown_[static_cast<size_t>(key)]; }
    bool pressed(Key key) const { return keysPressed_[static_cast<size_t>(key)]; }   // since the last endFrame()
    bool released(Key key) const { return keysReleased_[static_cast<size_t>(key)]; }
    bool down(MouseButton button) const { return mouseDown_[static_cast<size_t>(button)]; }
    bool pressed(MouseButton button) const { return mousePressed_[static_cast<size_t>(button)]; }
    bool released(MouseButton button) const { return mouseReleased_[static_cast<size_t>(button)]; }
    float mouseDeltaX() const { return mouseDx_; } // raw counts since the last endFrame()
    float mouseDeltaY() const { return mouseDy_; }
    float wheelX() const { return wheelX_; }
    float wheelY() const { return wheelY_; }
    float mouseX() const { return mouseX_; } // last known pointer position in the window
    float mouseY() const { return mouseY_; }

    // ---- gamepads (slot 0 .. MAX_GAMEPADS-1)
    bool gamepadConnected(int pad) const { return pad >= 0 && pad < MAX_GAMEPADS && pads_[static_cast<size_t>(pad)].connected; }
    int connectedGamepads() const;
    bool down(int pad, GamepadButton button) const;
    bool pressed(int pad, GamepadButton button) const;
    bool released(int pad, GamepadButton button) const;
    // With the dead zone applied: a radial dead zone, rescaled so the output still reaches 1.
    StickValue leftStick(int pad) const;
    StickValue rightStick(int pad) const;
    float leftTrigger(int pad) const;
    float rightTrigger(int pad) const;
    float rawAxis(int pad, GamepadAxis axis) const; // as the device reported it
    // stick: radius of the stick dead zone (0 .. 0.95), trigger: dead zone of the triggers (0 .. 0.95)
    void setGamepadDeadzones(float stick, float trigger);
    float stickDeadzone() const { return stickDeadzone_; }
    float triggerDeadzone() const { return triggerDeadzone_; }

  private:
    struct Pad {
        bool connected = false;
        std::array<float, GAMEPAD_AXIS_COUNT> axes{};
        std::bitset<GAMEPAD_BUTTON_COUNT> down, pressed, released;
    };
    void releaseEverything();
    const Pad *padOrNull(int pad) const { return (pad >= 0 && pad < MAX_GAMEPADS) ? &pads_[static_cast<size_t>(pad)] : nullptr; }

    std::bitset<KEY_COUNT> keysDown_, keysPressed_, keysReleased_;
    std::bitset<MOUSE_BUTTON_COUNT> mouseDown_, mousePressed_, mouseReleased_;
    std::array<Pad, MAX_GAMEPADS> pads_;
    TickInput tickEdges_; // latched until consumeForTick()
    std::string text_;
    float mouseDx_ = 0.0f, mouseDy_ = 0.0f, wheelX_ = 0.0f, wheelY_ = 0.0f, mouseX_ = 0.0f, mouseY_ = 0.0f;
    float stickDeadzone_ = 0.15f, triggerDeadzone_ = 0.05f;
    int64_t eventsApplied_ = 0;
};

} // namespace stok
