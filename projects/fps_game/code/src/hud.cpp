#include "fps_game/level.hpp"

#include "fps_game/components.hpp"
#include "fps_game/data.hpp"

#include "stok/game/gameplay.hpp"

#include <cstdint>
#include <cstdio>
#include <string>

// The HUD (Task 9.5): engine surface used is the gameplay façade only (uiShow/uiSetText/uiSetValue, find, data).

namespace fps_game {

void registerHudSystems(stok::SystemRegistrar &systems) {
    systems.add(stok::Stage::PostSimulation, "hud", [](stok::World &world, const stok::StageContext &) {
        namespace game = stok::game;
        static uint32_t seen = UINT32_MAX;
        if (game::callbacksStale(world, seen)) { // once per module load; a hidden document (a menu, Task 9.6) stays hidden
            game::uiShow(world, "hud");
        }
        float fraction = 1.0f;
        float current = 100.0f;
        const game::EntityId player = game::find(world, "player");
        if (game::alive(world, player)) {
            if (const Health *health = world.registry().try_get<Health>(static_cast<stok::Entity>(player))) {
                current = health->current;
                fraction = health->max > 0.0f ? health->current / health->max : 0.0f;
            }
        }
        char text[32];
        std::snprintf(text, sizeof text, "%d", static_cast<int>(current + 0.5f));
        game::uiSetValue(world, "hud", "health_fill", fraction);
        game::uiSetText(world, "hud", "health_text", text);
        const HudText *hud = game::data<HudText>(world, "hud");
        std::string ammo = hud ? hud->ammo : "-- / --";
        bool marker = false;
        if (game::alive(world, player)) {
            if (const Weapon *weapon = world.registry().try_get<Weapon>(static_cast<stok::Entity>(player))) { // Task 9.8: the weapon owns the ammo text
                ammo = weapon->reloading ? "reloading" : std::to_string(weapon->magazine) + " / " + std::to_string(weapon->reserve);
                marker = weapon->hitMarker > 0.0f;
            }
        }
        game::uiSetText(world, "hud", "ammo", ammo);
        game::uiSetText(world, "hud", "hitmarker", marker ? "X" : "");
        std::string objective = hud ? hud->objective : "";
        if (const ObjectiveData *steps = game::data<ObjectiveData>(world, "objective")) { // Task 9.10: the line follows the level's progress
            const std::string step = game::progress(world, "objective");
            objective = step == "survive" ? steps->survive : step == "exit" ? steps->exit : step == "done" ? steps->done : steps->findPanel;
        }
        game::uiSetText(world, "hud", "objective", objective);
    });
}

} // namespace fps_game
