#pragma once

// Private to the platform module: turns SDL events into InputEvents.

#include "stok/platform/input.hpp"

#include <SDL3/SDL.h>

namespace stok::detail {

// Fills `out` and returns true if the input layer cares about `event` (keys without key repeat, mouse,
// gamepads, and losing focus). Also opens and closes gamepads when SDL reports that they came or went.
bool translateSdlEvent(const SDL_Event &event, InputEvent &out);

// Closes every gamepad this layer opened (the last window is gone).
void closeAllGamepads();

SDL_Scancode scancodeOf(Key key);
// Key::Count_ if `scancode` has no Key.
Key keyOf(SDL_Scancode scancode);

} // namespace stok::detail
