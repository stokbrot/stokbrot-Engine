#include "stok/game/game_module.hpp"
#include "stok/game/gameplay.hpp"
#include "stok/scene/components.hpp"

#include <cstdint>
#include <string>

// A game module for the level scenario (decision 121). It never looks at the scene it is in: it counts fixed ticks and
//   tick  5: progress coins=7, loadLevel("scenes/b.scene")
//   tick 15: saveGame("s1"), progress coins=99                         (the game is in level b)
//   tick 20: loadLevel("scenes/a.scene")
//   tick 30: loadGame("s1")                                            (switches to b first, progress is 7 again)
//   tick 40: an entity named "coins_<progress>" says what the progress was
// tests/level_scenario.py checks which scene entities are left at the end.

namespace {

int64_t g_tick = 0;

void registerTypes(stok::TypeRegistry &) {}

void registerSystems(stok::SystemRegistrar &systems) {
    systems.add(stok::Stage::PostSimulation, "level_probe", [](stok::World &world, const stok::StageContext &) {
        ++g_tick;
        switch (g_tick) {
        case 5:
            stok::game::setProgress(world, "coins", "7");
            stok::game::loadLevel(world, "scenes/b.scene");
            break;
        case 15:
            stok::game::saveGame(world, "s1");
            stok::game::setProgress(world, "coins", "99");
            break;
        case 20:
            stok::game::loadLevel(world, "scenes/a.scene");
            break;
        case 30:
            stok::game::loadGame(world, "s1");
            break;
        case 40: {
            const stok::Entity entity = world.create();
            world.registry().emplace<stok::Name>(entity, "coins_" + stok::game::progress(world, "coins"));
            break;
        }
        default:
            break;
        }
    });
}

} // namespace

STOK_DEFINE_GAME_MODULE("level_probe", registerTypes, registerSystems, nullptr)
