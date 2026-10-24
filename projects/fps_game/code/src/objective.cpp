#include "fps_game/level.hpp"

#include "fps_game/components.hpp"
#include "fps_game/data.hpp"

#include "stok/game/gameplay.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

// The objective and the ambush (Task 9.10). The level's progress lives in the façade's progress map (so a save game keeps it): "objective" is
// find_panel (the start), survive (after "alarm.start"), exit (the ambush is cleared) or done; "ambush_clock" counts seconds since the alarm and
// "waves_done" the waves of project://data/spawn_table.json that were woken. A wave is `count` dormant enemies of the group named by `enemy`.
// Engine surface used: the gameplay façade and the World.

namespace fps_game {

namespace {

namespace game = stok::game;

void setStep(stok::World &world, const char *step) {
    game::setProgress(world, "objective", step);
}

int integer(stok::World &world, const char *key) {
    return std::atoi(game::progress(world, key).c_str());
}

// Wakes up to `count` dormant enemies of `group`: they go to where the player is now
int wake(stok::World &world, const std::string &group, int count) {
    const game::EntityId player = game::find(world, "player");
    int woken = 0;
    for (const stok::Entity entity : world.registry().view<Enemy>()) {
        Enemy &enemy = world.registry().get<Enemy>(entity);
        if (woken >= count) {
            break;
        }
        if (enemy.dormant && enemy.group == group && enemy.state != 5) {
            enemy.dormant = false;
            if (game::alive(world, player)) {
                enemy.hasLastKnown = true;
                enemy.lastKnown = game::position(world, player);
                enemy.state = 1; // Investigate: walk to the alarm's source, the player
                enemy.issued = false;
            }
            ++woken;
        }
    }
    return woken;
}

bool anyAmbushAlive(stok::World &world) {
    for (const stok::Entity entity : world.registry().view<Enemy>()) {
        const Enemy &enemy = world.registry().get<Enemy>(entity);
        if (!enemy.group.empty() && enemy.state != 5) {
            return true;
        }
    }
    return false;
}

void tick(stok::World &world, float dt) {
    if (game::progress(world, "objective").empty()) {
        setStep(world, "find_panel"); // a level started without the menu
    }
    if (game::progress(world, "objective") != "survive") {
        return;
    }
    const SpawnTable *table = game::data<SpawnTable>(world, "spawn_table");
    if (!table) {
        return;
    }
    char text[32];
    const float clock = static_cast<float>(std::atof(game::progress(world, "ambush_clock").c_str())) + dt;
    std::snprintf(text, sizeof text, "%.4f", clock);
    game::setProgress(world, "ambush_clock", text);
    int done = integer(world, "waves_done");
    while (done < static_cast<int>(table->waves.size()) && clock >= table->waves[done].delay) {
        wake(world, table->waves[done].enemy, table->waves[done].count);
        ++done;
        game::setProgress(world, "waves_done", std::to_string(done));
    }
    if (done >= static_cast<int>(table->waves.size()) && !anyAmbushAlive(world)) {
        setStep(world, "exit");
        game::emit(world, "door.open", game::find(world, "exit_door"));
        game::emit(world, "checkpoint"); // saves the game (level.cpp)
        game::emit(world, "objective.exit");
    }
}

} // namespace

void registerObjectiveSystems(stok::SystemRegistrar &systems) {
    systems.add(stok::Stage::PostSimulation, "objective", [](stok::World &world, const stok::StageContext &context) {
        static uint32_t seen = UINT32_MAX;
        if (game::callbacksStale(world, seen)) {
            game::onEvent(world, "game.start", [&world](game::EntityId) { // a new run: the first checkpoint is the start
                setStep(world, "find_panel");
                game::setProgress(world, "ambush_clock", "0");
                game::setProgress(world, "waves_done", "0");
                game::saveGame(world, "start");
                game::saveGame(world, "checkpoint");
            });
            game::onEvent(world, "alarm.start", [&world](game::EntityId) {
                if (game::progress(world, "objective") != "survive") {
                    setStep(world, "survive");
                    game::setProgress(world, "ambush_clock", "0");
                    game::setProgress(world, "waves_done", "0");
                }
            });
            game::onEvent(world, "level.exit", [&world](game::EntityId) {
                if (game::progress(world, "objective") == "exit") {
                    setStep(world, "done");
                    game::saveGame(world, "end"); // the record of a finished run
                    game::emit(world, "game.end");
                }
            });
        }
        tick(world, static_cast<float>(context.dt));
    });
}

} // namespace fps_game
