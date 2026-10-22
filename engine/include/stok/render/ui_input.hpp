#pragma once

#include "stok/core/export.hpp"

// Device input for the Dear ImGui overlay (Task 6.1). The renderer calls this itself before ImGui::NewFrame when RenderView::uiInput is
// set; it is public so a tool that owns its own ImGui context can do the same.
//
// What reaches ImGui, per frame: the pointer position (window units times `pointerScale`), the three main mouse buttons, the wheel,
// the keys ImGui has a name for (letters, digits, F1..F12, arrows, editing keys, keypad) and the Ctrl/Shift/Alt modifiers. A press and a
// release inside one frame are both delivered, in that order, so a fast click is not lost. Typed characters (InputState::textInput) go to
// text fields.

namespace stok {

class InputState;

// Needs a current ImGui context. `pointerScale` converts the window units InputState reports into ImGui's pixels (the renderer's target
// size divided by the window size).
STOK_API void feedUiInput(const InputState &input, float pointerScale);

} // namespace stok
