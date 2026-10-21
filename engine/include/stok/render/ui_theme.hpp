#pragma once

#include "stok/core/export.hpp"

// The look of every Dear ImGui window of the engine, editor and player (Task 2.12b).
//
// The renderer applies it when it creates the overlay (RendererConfig::ui); call it again after ImGui::GetStyle() was reset.
// Dark, slightly blue-grey panels, one orange accent (the "stok" colour), 4 px rounding, no window borders. Works on the
// ImGui context that is current.

namespace stok {

STOK_API void applyUiTheme();

} // namespace stok
