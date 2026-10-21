#pragma once

#include "stok/scene/reflection.hpp"

namespace fps_game {

// Hit points of anything that can be damaged.
struct Health {
    float current = 100.0f;
    float max = 100.0f;
};

// Describes the game's components to the engine (scene files, the inspector): "fps_game.Health".
void registerComponents(stok::TypeRegistry &registry);

} // namespace fps_game
