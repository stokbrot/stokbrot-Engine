#include "fps_game/components.hpp"

namespace fps_game {

void registerComponents(stok::TypeRegistry &registry) {
    registry.registerComponent<Health>("fps_game.Health")
        .field("current", &Health::current).range(0.0, 10000.0).tooltip("Hit points left")
        .field("max", &Health::max).range(1.0, 10000.0).tooltip("Hit points at full health");
}

} // namespace fps_game
