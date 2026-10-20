#include "sdl_input.hpp"

#include "stok/core/log.hpp"

#include <algorithm>
#include <array>

STOK_DECLARE_LOG_CATEGORY(Platform) // defined in window.cpp

namespace stok::detail {

namespace {

constexpr SDL_Scancode SCANCODES[KEY_COUNT] = {
#define STOK_KEY_SCANCODE(id, name, sdl) SDL_SCANCODE_##sdl,
    STOK_KEY_LIST(STOK_KEY_SCANCODE)
#undef STOK_KEY_SCANCODE
};

// scancode -> Key, built once from the same list, so the two directions cannot disagree
const std::array<uint8_t, SDL_SCANCODE_COUNT> &reverseTable() {
    static const std::array<uint8_t, SDL_SCANCODE_COUNT> table = [] {
        std::array<uint8_t, SDL_SCANCODE_COUNT> result;
        result.fill(static_cast<uint8_t>(Key::Count_));
        for (int key = 0; key < KEY_COUNT; ++key) {
            result[static_cast<size_t>(SCANCODES[key])] = static_cast<uint8_t>(key);
        }
        return result;
    }();
    return table;
}

struct PadSlot {
    SDL_Gamepad *gamepad = nullptr;
    SDL_JoystickID id = 0;
};
std::array<PadSlot, MAX_GAMEPADS> g_pads;

int slotOf(SDL_JoystickID id) {
    for (int i = 0; i < MAX_GAMEPADS; ++i) {
        if (g_pads[static_cast<size_t>(i)].gamepad && g_pads[static_cast<size_t>(i)].id == id) {
            return i;
        }
    }
    return -1;
}

bool mapButton(Uint8 sdlButton, GamepadButton &out) {
    switch (sdlButton) {
    case SDL_GAMEPAD_BUTTON_SOUTH: out = GamepadButton::South; return true;
    case SDL_GAMEPAD_BUTTON_EAST: out = GamepadButton::East; return true;
    case SDL_GAMEPAD_BUTTON_WEST: out = GamepadButton::West; return true;
    case SDL_GAMEPAD_BUTTON_NORTH: out = GamepadButton::North; return true;
    case SDL_GAMEPAD_BUTTON_BACK: out = GamepadButton::Back; return true;
    case SDL_GAMEPAD_BUTTON_GUIDE: out = GamepadButton::Guide; return true;
    case SDL_GAMEPAD_BUTTON_START: out = GamepadButton::Start; return true;
    case SDL_GAMEPAD_BUTTON_LEFT_STICK: out = GamepadButton::LeftStick; return true;
    case SDL_GAMEPAD_BUTTON_RIGHT_STICK: out = GamepadButton::RightStick; return true;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: out = GamepadButton::LeftShoulder; return true;
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: out = GamepadButton::RightShoulder; return true;
    case SDL_GAMEPAD_BUTTON_DPAD_UP: out = GamepadButton::DpadUp; return true;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: out = GamepadButton::DpadDown; return true;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: out = GamepadButton::DpadLeft; return true;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: out = GamepadButton::DpadRight; return true;
    default: return false; // paddles, touchpad and so on are not part of the device layer
    }
}

// SDL: sticks -32768 (left/UP) .. 32767 (right/DOWN), triggers 0 .. 32767. Ours: right and UP positive.
bool mapAxis(Uint8 sdlAxis, Sint16 raw, GamepadAxis &axis, float &value) {
    const float unit = std::clamp(static_cast<float>(raw) / 32767.0f, -1.0f, 1.0f);
    switch (sdlAxis) {
    case SDL_GAMEPAD_AXIS_LEFTX: axis = GamepadAxis::LeftX; value = unit; return true;
    case SDL_GAMEPAD_AXIS_LEFTY: axis = GamepadAxis::LeftY; value = -unit; return true;
    case SDL_GAMEPAD_AXIS_RIGHTX: axis = GamepadAxis::RightX; value = unit; return true;
    case SDL_GAMEPAD_AXIS_RIGHTY: axis = GamepadAxis::RightY; value = -unit; return true;
    case SDL_GAMEPAD_AXIS_LEFT_TRIGGER: axis = GamepadAxis::LeftTrigger; value = std::max(unit, 0.0f); return true;
    case SDL_GAMEPAD_AXIS_RIGHT_TRIGGER: axis = GamepadAxis::RightTrigger; value = std::max(unit, 0.0f); return true;
    default: return false;
    }
}

} // namespace

SDL_Scancode scancodeOf(Key key) { return SCANCODES[static_cast<size_t>(key)]; }

Key keyOf(SDL_Scancode scancode) {
    if (scancode < 0 || scancode >= SDL_SCANCODE_COUNT) {
        return Key::Count_;
    }
    return static_cast<Key>(reverseTable()[static_cast<size_t>(scancode)]);
}

void closeAllGamepads() {
    for (PadSlot &slot : g_pads) {
        if (slot.gamepad) {
            SDL_CloseGamepad(slot.gamepad);
        }
        slot = PadSlot{};
    }
}

bool translateSdlEvent(const SDL_Event &event, InputEvent &out) {
    out = InputEvent{};
    switch (event.type) {
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP: {
        if (event.key.repeat) {
            return false; // the operating system's key repeat is not a new press
        }
        const Key key = keyOf(event.key.scancode);
        if (key == Key::Count_) {
            return false;
        }
        out.type = event.type == SDL_EVENT_KEY_DOWN ? InputEventType::KeyDown : InputEventType::KeyUp;
        out.key = key;
        return true;
    }
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP: {
        static constexpr MouseButton BUTTONS[] = {MouseButton::Left, MouseButton::Middle, MouseButton::Right, MouseButton::X1, MouseButton::X2};
        if (event.button.button < 1 || event.button.button > 5) {
            return false;
        }
        out.type = event.type == SDL_EVENT_MOUSE_BUTTON_DOWN ? InputEventType::MouseButtonDown : InputEventType::MouseButtonUp;
        out.mouseButton = BUTTONS[event.button.button - 1];
        return true;
    }
    case SDL_EVENT_MOUSE_MOTION:
        out.type = InputEventType::MouseMove;
        out.dx = event.motion.xrel; // raw counts in relative mode
        out.dy = event.motion.yrel;
        out.hasPosition = true;
        out.x = event.motion.x;
        out.y = event.motion.y;
        return true;
    case SDL_EVENT_MOUSE_WHEEL:
        out.type = InputEventType::MouseWheel;
        out.dx = event.wheel.x;
        out.dy = event.wheel.y;
        return true;
    case SDL_EVENT_GAMEPAD_ADDED: {
        const auto free = std::find_if(g_pads.begin(), g_pads.end(), [](const PadSlot &s) { return s.gamepad == nullptr; });
        if (free == g_pads.end()) {
            STOK_LOG_WARN(Platform, "gamepad {} ignored: all {} slots are in use", event.gdevice.which, MAX_GAMEPADS);
            return false;
        }
        SDL_Gamepad *gamepad = SDL_OpenGamepad(event.gdevice.which);
        if (!gamepad) {
            STOK_LOG_WARN(Platform, "cannot open gamepad {}: {}", event.gdevice.which, SDL_GetError());
            return false;
        }
        free->gamepad = gamepad;
        free->id = event.gdevice.which;
        out.type = InputEventType::GamepadConnected;
        out.gamepad = static_cast<int>(free - g_pads.begin());
        STOK_LOG_INFO(Platform, "gamepad {} connected: {}", out.gamepad, SDL_GetGamepadName(gamepad) ? SDL_GetGamepadName(gamepad) : "?");
        return true;
    }
    case SDL_EVENT_GAMEPAD_REMOVED: {
        const int slot = slotOf(event.gdevice.which);
        if (slot < 0) {
            return false;
        }
        SDL_CloseGamepad(g_pads[static_cast<size_t>(slot)].gamepad);
        g_pads[static_cast<size_t>(slot)] = PadSlot{};
        out.type = InputEventType::GamepadDisconnected;
        out.gamepad = slot;
        STOK_LOG_INFO(Platform, "gamepad {} disconnected", slot);
        return true;
    }
    case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
        const int slot = slotOf(event.gaxis.which);
        if (slot < 0 || !mapAxis(event.gaxis.axis, event.gaxis.value, out.gamepadAxis, out.value)) {
            return false;
        }
        out.type = InputEventType::GamepadAxis;
        out.gamepad = slot;
        return true;
    }
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP: {
        const int slot = slotOf(event.gbutton.which);
        if (slot < 0 || !mapButton(event.gbutton.button, out.gamepadButton)) {
            return false;
        }
        out.type = event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN ? InputEventType::GamepadButtonDown : InputEventType::GamepadButtonUp;
        out.gamepad = slot;
        return true;
    }
    default:
        return false;
    }
}

} // namespace stok::detail
