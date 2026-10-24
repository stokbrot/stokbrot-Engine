#include "fps_game/components.hpp"
#include "fps_game/data.hpp"
#include "fps_game/level.hpp"

#include "stok/game/game_module.hpp"

#include <algorithm>

// The fps_game game module (Task 8.2, decision 061): registers the game's components and systems with the engine. Public engine headers only.

namespace {

void registerTypes(stok::TypeRegistry &types) {
    fps_game::registerComponents(types);
    fps_game::registerData(types);
}

void registerSystems(stok::SystemRegistrar &systems) {
    fps_game::registerLevelSystems(systems);
    fps_game::registerHudSystems(systems);
    fps_game::registerMenuSystems(systems);
    fps_game::registerWeaponSystems(systems);
    fps_game::registerEnemySystems(systems);
    fps_game::registerObjectiveSystems(systems);
    // Hit points stay between 0 and max, whoever changed them (the inspector, a scene file, other systems).
    systems.add(stok::Stage::PostSimulation, "clamp_health", [](stok::World &world, const stok::StageContext &) {
        for (const stok::Entity entity : world.registry().view<fps_game::Health>()) {
            fps_game::Health &health = world.registry().get<fps_game::Health>(entity);
            health.current = std::min(std::max(health.current, 0.0f), health.max);
        }
    });
}

} // namespace

STOK_DEFINE_GAME_MODULE("fps_game", registerTypes, registerSystems, nullptr)
