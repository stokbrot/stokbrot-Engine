#include "stok/render/ui_input.hpp"

#include "stok/platform/input.hpp"

#include <imgui.h>

namespace stok {

namespace {

ImGuiKey toImGuiKey(Key key) {
    switch (key) {
    case Key::A: return ImGuiKey_A;
    case Key::B: return ImGuiKey_B;
    case Key::C: return ImGuiKey_C;
    case Key::D: return ImGuiKey_D;
    case Key::E: return ImGuiKey_E;
    case Key::F: return ImGuiKey_F;
    case Key::G: return ImGuiKey_G;
    case Key::H: return ImGuiKey_H;
    case Key::I: return ImGuiKey_I;
    case Key::J: return ImGuiKey_J;
    case Key::K: return ImGuiKey_K;
    case Key::L: return ImGuiKey_L;
    case Key::M: return ImGuiKey_M;
    case Key::N: return ImGuiKey_N;
    case Key::O: return ImGuiKey_O;
    case Key::P: return ImGuiKey_P;
    case Key::Q: return ImGuiKey_Q;
    case Key::R: return ImGuiKey_R;
    case Key::S: return ImGuiKey_S;
    case Key::T: return ImGuiKey_T;
    case Key::U: return ImGuiKey_U;
    case Key::V: return ImGuiKey_V;
    case Key::W: return ImGuiKey_W;
    case Key::X: return ImGuiKey_X;
    case Key::Y: return ImGuiKey_Y;
    case Key::Z: return ImGuiKey_Z;
    case Key::Digit0: return ImGuiKey_0;
    case Key::Digit1: return ImGuiKey_1;
    case Key::Digit2: return ImGuiKey_2;
    case Key::Digit3: return ImGuiKey_3;
    case Key::Digit4: return ImGuiKey_4;
    case Key::Digit5: return ImGuiKey_5;
    case Key::Digit6: return ImGuiKey_6;
    case Key::Digit7: return ImGuiKey_7;
    case Key::Digit8: return ImGuiKey_8;
    case Key::Digit9: return ImGuiKey_9;
    case Key::F1: return ImGuiKey_F1;
    case Key::F2: return ImGuiKey_F2;
    case Key::F3: return ImGuiKey_F3;
    case Key::F4: return ImGuiKey_F4;
    case Key::F5: return ImGuiKey_F5;
    case Key::F6: return ImGuiKey_F6;
    case Key::F7: return ImGuiKey_F7;
    case Key::F8: return ImGuiKey_F8;
    case Key::F9: return ImGuiKey_F9;
    case Key::F10: return ImGuiKey_F10;
    case Key::F11: return ImGuiKey_F11;
    case Key::F12: return ImGuiKey_F12;
    case Key::Up: return ImGuiKey_UpArrow;
    case Key::Down: return ImGuiKey_DownArrow;
    case Key::Left: return ImGuiKey_LeftArrow;
    case Key::Right: return ImGuiKey_RightArrow;
    case Key::Space: return ImGuiKey_Space;
    case Key::Enter: return ImGuiKey_Enter;
    case Key::Escape: return ImGuiKey_Escape;
    case Key::Tab: return ImGuiKey_Tab;
    case Key::Backspace: return ImGuiKey_Backspace;
    case Key::Delete: return ImGuiKey_Delete;
    case Key::Insert: return ImGuiKey_Insert;
    case Key::Home: return ImGuiKey_Home;
    case Key::End: return ImGuiKey_End;
    case Key::PageUp: return ImGuiKey_PageUp;
    case Key::PageDown: return ImGuiKey_PageDown;
    case Key::Grave: return ImGuiKey_GraveAccent;
    case Key::Minus: return ImGuiKey_Minus;
    case Key::Equals: return ImGuiKey_Equal;
    case Key::LeftBracket: return ImGuiKey_LeftBracket;
    case Key::RightBracket: return ImGuiKey_RightBracket;
    case Key::Backslash: return ImGuiKey_Backslash;
    case Key::Semicolon: return ImGuiKey_Semicolon;
    case Key::Apostrophe: return ImGuiKey_Apostrophe;
    case Key::Comma: return ImGuiKey_Comma;
    case Key::Period: return ImGuiKey_Period;
    case Key::Slash: return ImGuiKey_Slash;
    case Key::CapsLock: return ImGuiKey_CapsLock;
    case Key::Keypad0: return ImGuiKey_Keypad0;
    case Key::Keypad1: return ImGuiKey_Keypad1;
    case Key::Keypad2: return ImGuiKey_Keypad2;
    case Key::Keypad3: return ImGuiKey_Keypad3;
    case Key::Keypad4: return ImGuiKey_Keypad4;
    case Key::Keypad5: return ImGuiKey_Keypad5;
    case Key::Keypad6: return ImGuiKey_Keypad6;
    case Key::Keypad7: return ImGuiKey_Keypad7;
    case Key::Keypad8: return ImGuiKey_Keypad8;
    case Key::Keypad9: return ImGuiKey_Keypad9;
    case Key::KeypadEnter: return ImGuiKey_KeypadEnter;
    case Key::KeypadPlus: return ImGuiKey_KeypadAdd;
    case Key::KeypadMinus: return ImGuiKey_KeypadSubtract;
    case Key::KeypadMultiply: return ImGuiKey_KeypadMultiply;
    case Key::KeypadDivide: return ImGuiKey_KeypadDivide;
    case Key::KeypadPeriod: return ImGuiKey_KeypadDecimal;
    // the modifier keys travel as ImGuiMod_* below
    case Key::LeftShift:
    case Key::RightShift:
    case Key::LeftCtrl:
    case Key::RightCtrl:
    case Key::LeftAlt:
    case Key::RightAlt:
    case Key::Count_:
        break;
    }
    return ImGuiKey_None;
}

// Delivers the edges of this frame in order (press, then release) and ends in the state the device is in now.
template <typename Add, typename Pressed, typename Released, typename Down>
void deliver(Add add, Pressed pressed, Released released, Down down) {
    if (pressed) {
        add(true);
    }
    if (released) {
        add(false);
        if (pressed && down) { // released and pressed again within the frame: the order is lost, the state is not
            add(true);
        }
    } else if (!pressed) {
        add(down);
    }
}

} // namespace

void feedUiInput(const InputState &input, float pointerScale) {
    ImGuiIO &io = ImGui::GetIO();
    io.AddMousePosEvent(input.mouseX() * pointerScale, input.mouseY() * pointerScale);
    const MouseButton buttons[] = {MouseButton::Left, MouseButton::Right, MouseButton::Middle}; // ImGui's order: left, right, middle
    for (int i = 0; i < 3; ++i) {
        const MouseButton button = buttons[i];
        deliver([&](bool isDown) { io.AddMouseButtonEvent(i, isDown); }, input.pressed(button), input.released(button), input.down(button));
    }
    if (input.wheelX() != 0.0f || input.wheelY() != 0.0f) {
        io.AddMouseWheelEvent(input.wheelX(), input.wheelY());
    }
    if (!input.textInput().empty()) {
        io.AddInputCharactersUTF8(input.textInput().c_str());
    }
    for (int i = 0; i < KEY_COUNT; ++i) {
        const Key key = static_cast<Key>(i);
        const ImGuiKey mapped = toImGuiKey(key);
        if (mapped != ImGuiKey_None) {
            deliver([&](bool isDown) { io.AddKeyEvent(mapped, isDown); }, input.pressed(key), input.released(key), input.down(key));
        }
    }
    io.AddKeyEvent(ImGuiMod_Ctrl, input.down(Key::LeftCtrl) || input.down(Key::RightCtrl));
    io.AddKeyEvent(ImGuiMod_Shift, input.down(Key::LeftShift) || input.down(Key::RightShift));
    io.AddKeyEvent(ImGuiMod_Alt, input.down(Key::LeftAlt) || input.down(Key::RightAlt));
}

} // namespace stok
