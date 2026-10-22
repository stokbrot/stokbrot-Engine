#include "stok/platform/input.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace stok {

namespace {

bool equalsIgnoreCase(std::string_view a, std::string_view b) {
    return a.size() == b.size() &&
           std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
               return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
           });
}

constexpr const char *KEY_NAMES[KEY_COUNT] = {
#define STOK_KEY_NAME(id, name, sdl) name,
    STOK_KEY_LIST(STOK_KEY_NAME)
#undef STOK_KEY_NAME
};

constexpr const char *MOUSE_BUTTON_NAMES[MOUSE_BUTTON_COUNT] = {"Left", "Middle", "Right", "X1", "X2"};

constexpr const char *GAMEPAD_BUTTON_NAMES[GAMEPAD_BUTTON_COUNT] = {
    "South", "East", "West", "North", "Back", "Guide", "Start", "LeftStick", "RightStick", "LeftShoulder",
    "RightShoulder", "DpadUp", "DpadDown", "DpadLeft", "DpadRight"};

constexpr const char *GAMEPAD_AXIS_NAMES[GAMEPAD_AXIS_COUNT] = {"LeftX", "LeftY", "RightX", "RightY", "LeftTrigger", "RightTrigger"};

template <size_t N, typename Enum>
bool parseName(const char *const (&names)[N], std::string_view text, Enum &out) {
    for (size_t i = 0; i < N; ++i) {
        if (equalsIgnoreCase(text, names[i])) {
            out = static_cast<Enum>(i);
            return true;
        }
    }
    return false;
}

float clampUnit(float value, float low, float high) { return std::min(std::max(value, low), high); }

} // namespace

const char *keyName(Key key) { return static_cast<int>(key) < KEY_COUNT ? KEY_NAMES[static_cast<size_t>(key)] : "?"; }
const char *mouseButtonName(MouseButton button) { return static_cast<int>(button) < MOUSE_BUTTON_COUNT ? MOUSE_BUTTON_NAMES[static_cast<size_t>(button)] : "?"; }
const char *gamepadButtonName(GamepadButton button) { return static_cast<int>(button) < GAMEPAD_BUTTON_COUNT ? GAMEPAD_BUTTON_NAMES[static_cast<size_t>(button)] : "?"; }
const char *gamepadAxisName(GamepadAxis axis) { return static_cast<int>(axis) < GAMEPAD_AXIS_COUNT ? GAMEPAD_AXIS_NAMES[static_cast<size_t>(axis)] : "?"; }

bool parseKey(std::string_view name, Key &out) { return parseName(KEY_NAMES, name, out); }
bool parseMouseButton(std::string_view name, MouseButton &out) { return parseName(MOUSE_BUTTON_NAMES, name, out); }
bool parseGamepadButton(std::string_view name, GamepadButton &out) { return parseName(GAMEPAD_BUTTON_NAMES, name, out); }
bool parseGamepadAxis(std::string_view name, GamepadAxis &out) { return parseName(GAMEPAD_AXIS_NAMES, name, out); }

const char *inputEventTypeName(InputEventType type) {
    switch (type) {
    case InputEventType::KeyDown: return "key_down";
    case InputEventType::KeyUp: return "key_up";
    case InputEventType::MouseButtonDown: return "mouse_down";
    case InputEventType::MouseButtonUp: return "mouse_up";
    case InputEventType::MouseMove: return "mouse_move";
    case InputEventType::MouseWheel: return "mouse_wheel";
    case InputEventType::GamepadConnected: return "gamepad_connected";
    case InputEventType::GamepadDisconnected: return "gamepad_disconnected";
    case InputEventType::GamepadAxis: return "gamepad_axis";
    case InputEventType::GamepadButtonDown: return "gamepad_down";
    case InputEventType::GamepadButtonUp: return "gamepad_up";
    case InputEventType::FocusLost: return "focus_lost";
    }
    return "?";
}

bool TickInput::any() const {
    if (keysPressed.any() || keysReleased.any() || mousePressed.any() || mouseReleased.any()) {
        return true;
    }
    for (int pad = 0; pad < MAX_GAMEPADS; ++pad) {
        if (gamepadPressed[static_cast<size_t>(pad)].any() || gamepadReleased[static_cast<size_t>(pad)].any()) {
            return true;
        }
    }
    return false;
}

void InputState::apply(const InputEvent &event) {
    ++eventsApplied_;
    const size_t pad = static_cast<size_t>(event.gamepad);
    const bool padOk = event.gamepad >= 0 && event.gamepad < MAX_GAMEPADS;

    switch (event.type) {
    case InputEventType::KeyDown: {
        const size_t key = static_cast<size_t>(event.key);
        if (key < KEY_COUNT && !keysDown_[key]) { // a key that is already down is an OS key repeat
            keysDown_[key] = true;
            keysPressed_[key] = true;
            tickEdges_.keysPressed[key] = true;
        }
        break;
    }
    case InputEventType::KeyUp: {
        const size_t key = static_cast<size_t>(event.key);
        if (key < KEY_COUNT && keysDown_[key]) {
            keysDown_[key] = false;
            keysReleased_[key] = true;
            tickEdges_.keysReleased[key] = true;
        }
        break;
    }
    case InputEventType::MouseButtonDown: {
        const size_t button = static_cast<size_t>(event.mouseButton);
        if (button < MOUSE_BUTTON_COUNT && !mouseDown_[button]) {
            mouseDown_[button] = true;
            mousePressed_[button] = true;
            tickEdges_.mousePressed[button] = true;
        }
        break;
    }
    case InputEventType::MouseButtonUp: {
        const size_t button = static_cast<size_t>(event.mouseButton);
        if (button < MOUSE_BUTTON_COUNT && mouseDown_[button]) {
            mouseDown_[button] = false;
            mouseReleased_[button] = true;
            tickEdges_.mouseReleased[button] = true;
        }
        break;
    }
    case InputEventType::MouseMove:
        mouseDx_ += event.dx;
        mouseDy_ += event.dy;
        if (event.hasPosition) {
            mouseX_ = event.x;
            mouseY_ = event.y;
        }
        break;
    case InputEventType::MouseWheel:
        wheelX_ += event.dx;
        wheelY_ += event.dy;
        break;
    case InputEventType::GamepadConnected:
        if (padOk) {
            pads_[pad] = Pad{};
            pads_[pad].connected = true;
        }
        break;
    case InputEventType::GamepadDisconnected:
        if (padOk && pads_[pad].connected) {
            for (size_t b = 0; b < GAMEPAD_BUTTON_COUNT; ++b) { // whatever was held is released, and a tick sees it
                if (pads_[pad].down[b]) {
                    pads_[pad].released[b] = true;
                    tickEdges_.gamepadReleased[pad][b] = true;
                }
            }
            pads_[pad].down.reset();
            pads_[pad].axes.fill(0.0f);
            pads_[pad].connected = false;
        }
        break;
    case InputEventType::GamepadAxis:
        if (padOk && pads_[pad].connected && static_cast<int>(event.gamepadAxis) < GAMEPAD_AXIS_COUNT) {
            const bool trigger = event.gamepadAxis == GamepadAxis::LeftTrigger || event.gamepadAxis == GamepadAxis::RightTrigger;
            pads_[pad].axes[static_cast<size_t>(event.gamepadAxis)] = clampUnit(event.value, trigger ? 0.0f : -1.0f, 1.0f);
        }
        break;
    case InputEventType::GamepadButtonDown:
        if (padOk && pads_[pad].connected && static_cast<int>(event.gamepadButton) < GAMEPAD_BUTTON_COUNT) {
            const size_t b = static_cast<size_t>(event.gamepadButton);
            if (!pads_[pad].down[b]) {
                pads_[pad].down[b] = true;
                pads_[pad].pressed[b] = true;
                tickEdges_.gamepadPressed[pad][b] = true;
            }
        }
        break;
    case InputEventType::GamepadButtonUp:
        if (padOk && pads_[pad].connected && static_cast<int>(event.gamepadButton) < GAMEPAD_BUTTON_COUNT) {
            const size_t b = static_cast<size_t>(event.gamepadButton);
            if (pads_[pad].down[b]) {
                pads_[pad].down[b] = false;
                pads_[pad].released[b] = true;
                tickEdges_.gamepadReleased[pad][b] = true;
            }
        }
        break;
    case InputEventType::FocusLost:
        releaseEverything();
        break;
    }
}

void InputState::releaseEverything() {
    for (size_t key = 0; key < KEY_COUNT; ++key) {
        if (keysDown_[key]) {
            keysDown_[key] = false;
            keysReleased_[key] = true;
            tickEdges_.keysReleased[key] = true;
        }
    }
    for (size_t button = 0; button < MOUSE_BUTTON_COUNT; ++button) {
        if (mouseDown_[button]) {
            mouseDown_[button] = false;
            mouseReleased_[button] = true;
            tickEdges_.mouseReleased[button] = true;
        }
    }
    for (size_t pad = 0; pad < MAX_GAMEPADS; ++pad) {
        for (size_t b = 0; b < GAMEPAD_BUTTON_COUNT; ++b) {
            if (pads_[pad].down[b]) {
                pads_[pad].down[b] = false;
                pads_[pad].released[b] = true;
                tickEdges_.gamepadReleased[pad][b] = true;
            }
        }
    }
}

void InputState::endFrame() {
    keysPressed_.reset();
    keysReleased_.reset();
    mousePressed_.reset();
    mouseReleased_.reset();
    for (Pad &pad : pads_) {
        pad.pressed.reset();
        pad.released.reset();
    }
    mouseDx_ = mouseDy_ = wheelX_ = wheelY_ = 0.0f;
    text_.clear();
}

TickInput InputState::consumeForTick() {
    TickInput edges = tickEdges_;
    tickEdges_ = TickInput{};
    return edges;
}

int InputState::connectedGamepads() const {
    return static_cast<int>(std::count_if(pads_.begin(), pads_.end(), [](const Pad &pad) { return pad.connected; }));
}

bool InputState::down(int pad, GamepadButton button) const {
    const Pad *p = padOrNull(pad);
    return p && p->down[static_cast<size_t>(button)];
}
bool InputState::pressed(int pad, GamepadButton button) const {
    const Pad *p = padOrNull(pad);
    return p && p->pressed[static_cast<size_t>(button)];
}
bool InputState::released(int pad, GamepadButton button) const {
    const Pad *p = padOrNull(pad);
    return p && p->released[static_cast<size_t>(button)];
}

float InputState::rawAxis(int pad, GamepadAxis axis) const {
    const Pad *p = padOrNull(pad);
    return p ? p->axes[static_cast<size_t>(axis)] : 0.0f;
}

namespace {

// Radial dead zone: inside the circle the stick reads exactly zero; outside it the value is rescaled so
// the rim of the dead zone maps to 0 and full deflection still maps to 1. The direction is preserved.
StickValue applyStickDeadzone(float x, float y, float deadzone) {
    const float magnitude = std::sqrt(x * x + y * y);
    if (magnitude <= deadzone || magnitude == 0.0f) {
        return {};
    }
    const float scale = (std::min(magnitude, 1.0f) - deadzone) / (1.0f - deadzone) / magnitude;
    return {x * scale, y * scale};
}

float applyTriggerDeadzone(float value, float deadzone) {
    return value <= deadzone ? 0.0f : (value - deadzone) / (1.0f - deadzone);
}

} // namespace

StickValue InputState::leftStick(int pad) const {
    return applyStickDeadzone(rawAxis(pad, GamepadAxis::LeftX), rawAxis(pad, GamepadAxis::LeftY), stickDeadzone_);
}
StickValue InputState::rightStick(int pad) const {
    return applyStickDeadzone(rawAxis(pad, GamepadAxis::RightX), rawAxis(pad, GamepadAxis::RightY), stickDeadzone_);
}
float InputState::leftTrigger(int pad) const { return applyTriggerDeadzone(rawAxis(pad, GamepadAxis::LeftTrigger), triggerDeadzone_); }
float InputState::rightTrigger(int pad) const { return applyTriggerDeadzone(rawAxis(pad, GamepadAxis::RightTrigger), triggerDeadzone_); }

void InputState::setGamepadDeadzones(float stick, float trigger) {
    stickDeadzone_ = clampUnit(stick, 0.0f, 0.95f);
    triggerDeadzone_ = clampUnit(trigger, 0.0f, 0.95f);
}

} // namespace stok
