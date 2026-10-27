#include "stok/game.hpp"

// Spin: the sample component of {{name}}. Add it to an entity in the Inspector and it turns. Save the file and the game code rebuilds.

struct Spin {
    float degreesPerSecond = 90.0f;

    void update(game::Entity self, float dt) { self.rotateY(degreesPerSecond * dt); }
};
STOK_COMPONENT(Spin, degreesPerSecond)
