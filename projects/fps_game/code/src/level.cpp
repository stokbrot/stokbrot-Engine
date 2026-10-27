#include "fps_game/level.hpp"

#include "fps_game/components.hpp"
#include "fps_game/data.hpp"
#include "stok/game/gameplay.hpp"

#include <algorithm>
#include <cstdint>
#include <vector>

// Game code for the door and the alarm. Engine surface used: the façade (stok/game/gameplay.hpp),
// the World and the module API.

namespace fps_game {

namespace {

namespace game = stok::game;

std::vector<game::TimerId>
    g_alarmTimers; // cancelled when a save game loads: they belong to the run that was replaced

// "alarm.start": every step of the data file becomes a timer; what a step does is looked up when it
// fires
void startAlarm(stok::World &world, game::EntityId) {
    const AlarmSequence *alarm = game::data<AlarmSequence>(world, "alarm");
    if (!alarm) {
        return;
    }
    for (const AlarmStep &step : alarm->steps) {
        g_alarmTimers.push_back(game::after(world, step.at, [&world, step] {
            const game::EntityId target = game::find(world, step.target);
            if (!step.sound.empty()) {
                game::playSound(world, step.sound, game::position(world, target));
            }
            if (!step.event.empty()) {
                game::emit(world, step.event, target);
            }
        }));
    }
}

void openDoor(stok::World &world, game::EntityId subject) {
    if (game::alive(world, subject)) {
        if (Door *door = world.registry().try_get<Door>(static_cast<stok::Entity>(subject))) {
            door->open = true;
        }
    }
}

// "buttons": the nearest Button the player stands at shows the prompt document; Interact uses it
// (event on the target, sound, popup)
void updateButtons(stok::World &world) {
    static uint32_t seen = UINT32_MAX;
    static bool promptShown = false;
    static std::string promptText;
    static game::TimerId popupTimer = 0;
    if (game::callbacksStale(world, seen)) { // first run and after a module reload: documents and
                                             // timers of the old code are gone
        promptShown = false;
        promptText.clear();
        popupTimer = 0;
        game::uiHide(world, "prompt");
        game::uiHide(world, "popup");
    }
    const game::EntityId player = game::find(world, "player");
    stok::Entity best = entt::null;
    float bestDistance = 1e30f;
    if (game::alive(world, player)) {
        for (const stok::Entity entity : world.registry().view<Button>()) {
            const Button &button = world.registry().get<Button>(entity);
            const float distance =
                glm::distance(game::position(world, player),
                              game::position(world, static_cast<game::EntityId>(entity)));
            if (distance <= button.radius && distance < bestDistance &&
                !(button.once && button.presses > 0)) {
                best = entity;
                bestDistance = distance;
            }
        }
    }
    const bool wantPrompt = best != entt::null;
    if (wantPrompt && world.registry().get<Button>(best).prompt !=
                          promptText) { // set when it changes, not every frame
        promptText = world.registry().get<Button>(best).prompt;
        game::uiSetText(world, "prompt", "prompt_text", promptText);
    }
    if (wantPrompt != promptShown) {
        promptShown = wantPrompt;
        wantPrompt ? game::uiShow(world, "prompt") : game::uiHide(world, "prompt");
    }
    if (!wantPrompt || !game::actionPressed(world, "Interact")) {
        return;
    }
    Button &button = world.registry().get<Button>(best);
    const game::EntityId self = static_cast<game::EntityId>(best);
    ++button.presses;
    if (!button.sound.empty()) {
        game::playSound(world, button.sound, game::position(world, self));
    }
    if (!button.event.empty()) {
        game::emit(world, button.event, game::find(world, button.target));
    }
    game::cancel(world, popupTimer);
    game::uiSetText(world, "popup", "popup_text", button.message);
    game::uiShow(world, "popup");
    popupTimer = game::after(world, button.seconds, [&world] { game::uiHide(world, "popup"); });
}

} // namespace

void registerLevelSystems(stok::SystemRegistrar &systems) {
    // handlers are code of this module: registered on the first tick and again after every module
    // reload
    systems.add(
        stok::Stage::PreSimulation, "level_handlers",
        [](stok::World &world, const stok::StageContext &) {
            static uint32_t seen = UINT32_MAX;
            if (game::callbacksStale(world, seen)) {
                game::onEvent(world, "alarm.start",
                              [&world](game::EntityId subject) { startAlarm(world, subject); });
                game::onEvent(world, "door.open",
                              [&world](game::EntityId subject) { openDoor(world, subject); });
                game::onEvent(world, "game.loaded", [&world](game::EntityId) {
                    for (const game::TimerId id : g_alarmTimers) {
                        game::cancel(world, id);
                    }
                    g_alarmTimers.clear();
                });
                // Task 9.7: a checkpoint trigger saves the game (entities with Saved + the progress
                // counter)
                game::onEvent(world, "checkpoint", [&world](game::EntityId) {
                    game::setProgress(
                        world, "checkpoints",
                        std::to_string(std::atoi(game::progress(world, "checkpoints").c_str()) +
                                       1));
                    game::saveGame(world, "checkpoint");
                });
                // Task 9.4: an animation event named "footstep" (a controller file lists it) plays
                // the step sound where its entity is
                game::onEvent(world, "footstep", [&world](game::EntityId subject) {
                    game::playSound(world, "footstep.default", game::position(world, subject));
                });
            }
        });
    systems.add(stok::Stage::PreSimulation, "movers",
                [](stok::World &world, const stok::StageContext &context) {
                    for (const stok::Entity entity : world.registry().view<Mover>()) {
                        const game::EntityId id = static_cast<game::EntityId>(entity);
                        game::setPosition(world, id,
                                          game::position(world, id) +
                                              world.registry().get<Mover>(entity).velocity *
                                                  static_cast<float>(context.dt));
                    }
                });
    systems.add(stok::Stage::PostSimulation, "ray_probes",
                [](stok::World &world, const stok::StageContext &) {
                    for (const stok::Entity entity : world.registry().view<RayProbe>()) {
                        RayProbe &probe = world.registry().get<RayProbe>(entity);
                        if (probe.done) {
                            continue;
                        }
                        const game::EntityId self = static_cast<game::EntityId>(entity);
                        const auto hit = game::raycast(world, game::position(world, self),
                                                       probe.direction, probe.maxDistance);
                        if (!hit) {
                            continue;
                        }
                        probe.done = true; // before emit: a handler must not see it armed again
                        probe.hitName = game::name(world, hit->entity);
                        probe.hitDistance = hit->distance;
                        probe.hitSurface = hit->surface;
                        if (!probe.event.empty()) {
                            game::emit(world, probe.event, hit->entity);
                        }
                    }
                });
    systems.add(stok::Stage::PostSimulation, "triggers",
                [](stok::World &world, const stok::StageContext &) {
                    for (const stok::Entity entity : world.registry().view<Trigger>()) {
                        Trigger &trigger = world.registry().get<Trigger>(entity);
                        const game::EntityId self = static_cast<game::EntityId>(entity);
                        const game::EntityId watched = game::find(world, trigger.watch);
                        if (!trigger.fired && watched != game::NO_ENTITY &&
                            glm::distance(game::position(world, watched),
                                          game::position(world, self)) <= trigger.radius) {
                            trigger.fired =
                                true; // before emit: a handler must not see it armed again
                            game::emit(world, trigger.event, self);
                        }
                    }
                });
    systems.add(stok::Stage::PostSimulation, "buttons",
                [](stok::World &world, const stok::StageContext &) { updateButtons(world); });
    systems.add(stok::Stage::PostSimulation, "doors",
                [](stok::World &world, const stok::StageContext &context) {
                    for (const stok::Entity entity : world.registry().view<Door>()) {
                        Door &door = world.registry().get<Door>(entity);
                        const float target = door.open ? door.openHeight : 0.0f;
                        const float step = door.speed * static_cast<float>(context.dt);
                        door.progress += std::clamp(target - door.progress, -step, step);
                        const game::EntityId id = static_cast<game::EntityId>(entity);
                        glm::vec3 p = game::position(world, id);
                        // smooth start and stop: the motion follows smoothstep of the progress
                        // (same end points, so the open and shut heights are exact)
                        const float t =
                            door.openHeight > 0.0f
                                ? std::clamp(door.progress / door.openHeight, 0.0f, 1.0f)
                                : 1.0f;
                        p.y = door.closedY + (door.openHeight > 0.0f
                                                  ? door.openHeight * t * t * (3.0f - 2.0f * t)
                                                  : door.progress);
                        game::setPosition(world, id, p);
                    }
                });
}

} // namespace fps_game
