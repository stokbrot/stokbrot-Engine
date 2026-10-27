#pragma once

// The one header for game code (decision 117): `#include "stok/game.hpp"` gives a game module everything it needs for components that carry
// their own behaviour. See stok/game/behaviour.hpp for the hooks and STOK_COMPONENT, stok/game/entity.hpp for game::Entity, and
// stok/game/gameplay.hpp for the free functions (UI, saves, navigation, settings) that game::Entity does not wrap: ::stok::game::uiShow(self.world(), ...).
//
//   #include "stok/game.hpp"
//
//   struct Spin {
//       float degreesPerSecond = 90.0f;
//       void update(game::Entity self, float dt) { self.rotateY(degreesPerSecond * dt); }
//   };
//   STOK_COMPONENT(Spin, degreesPerSecond)

#include "stok/game/behaviour.hpp"
#include "stok/game/entity.hpp"
#include "stok/game/gameplay.hpp"
#include "stok/game/module_parts.hpp"
#include "stok/scene/components.hpp"
#include "stok/scene/reflection.hpp"
#include "stok/scene/world.hpp"

#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <string>
#include <string_view>
#include <vector>

namespace game = stok::game; // a repeated identical alias is legal, game files may declare it too
