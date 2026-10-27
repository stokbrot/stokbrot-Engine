#pragma once

#include "stok/core/event_bus.hpp"
#include "stok/core/export.hpp"
#include "stok/game/gameplay.hpp"
#include "stok/physics/physics_world.hpp"
#include "stok/runtime/audio_runtime.hpp"
#include "stok/runtime/nav_runtime.hpp"
#include "stok/runtime/physics_runtime.hpp"
#include "stok/runtime/player_runtime.hpp"
#include "stok/scene/world.hpp"

// The one place that connects the gameplay facade (stok/game/gameplay.hpp) to physics, navigation,
// the player and audio (Task 9.1 to 9.3, 9.9). The player and the editor's Play mode both call it,
// so a game component (fps_game's Button, a weapon) behaves the same in both (decision 108).
//
//   game::Gameplay gameplay(world);
//   stok::connectGameplay(gameplay, &physics, &player, &nav);      // raycast, nav path, look, look
//   kick auto triggers = stok::forwardPhysicsTriggers(world, gameplay); // PhysicsTriggerEvent ->
//   GameEvent (keep it alive) stok::connectGameplayAudio(gameplay, audio);                   //
//   playSound
//
// Every object passed in must outlive the Gameplay (or the backends must be replaced first). A null
// pointer leaves that backend unset.

namespace stok {

// The physics world every program that runs game code uses: the surface names a Collider's
// `surface` may name (impact and footstep sounds).
STOK_API PhysicsConfig gameplayPhysicsConfig();

STOK_API void connectGameplay(game::Gameplay &gameplay, PhysicsRuntime *physics,
                              PlayerRuntime *player, NavRuntime *nav);
STOK_API void connectGameplayAudio(game::Gameplay &gameplay, AudioRuntime &audio);
STOK_API EventBus::Subscription forwardPhysicsTriggers(World &world, game::Gameplay &gameplay);

} // namespace stok
