#include "stok/runtime/gameplay_glue.hpp"

#include <utility>

namespace stok {

PhysicsConfig gameplayPhysicsConfig() {
    PhysicsConfig config;
    config.surfaces = {"default", "stone", "metal", "flesh", "wood", "dirt"}; // Task 9.8
    return config;
}

void connectGameplay(game::Gameplay &gameplay, PhysicsRuntime *physics, PlayerRuntime *player,
                     NavRuntime *nav) {
    if (physics) {
        gameplay.setRaycastBackend(
            [physics, player](const glm::vec3 &origin, const glm::vec3 &direction,
                              float maxDistance,
                              game::EntityId ignore) -> std::optional<game::RayHit> {
                const bool hasIgnore = ignore != game::NO_ENTITY;
                const std::optional<PhysicsRayHit> hit = physics->raycast(
                    origin, direction, maxDistance,
                    hasIgnore ? static_cast<Entity>(ignore) : Entity{entt::null},
                    player && hasIgnore ? player->characterBodyOf(static_cast<Entity>(ignore))
                                        : PhysicsBodyId{});
                if (!hit) {
                    return std::nullopt;
                }
                return game::RayHit{hit->entity == entt::null
                                        ? game::NO_ENTITY
                                        : static_cast<game::EntityId>(hit->entity),
                                    hit->point, hit->normal, hit->distance, hit->surface};
            });
    }
    if (nav) {
        gameplay.setNavPathBackend([nav](const glm::vec3 &from, const glm::vec3 &to) {
            game::NavRoute route;
            NavPath path = nav->findPath(from, to);
            route.found = path.found();
            route.points = std::move(path.points);
            route.length = path.length;
            return route;
        });
    }
    if (player) {
        gameplay.setLookBackend([player] { return player->lookAngles(); });
        gameplay.setLookKickBackend(
            [player](float yaw, float pitch) { player->addLook(yaw, pitch); });
    }
}

void connectGameplayAudio(game::Gameplay &gameplay, AudioRuntime &audio) {
    AudioRuntime *raw = &audio;
    gameplay.setSoundBackend(
        [raw](std::string_view name, const glm::vec3 &position) { raw->play(name, position); });
}

EventBus::Subscription forwardPhysicsTriggers(World &world, game::Gameplay &gameplay) {
    game::Gameplay *target = &gameplay;
    return world.events().subscribe<PhysicsTriggerEvent>(
        [target](const PhysicsTriggerEvent &event) {
            target->emit(event.name, event.subject == entt::null
                                         ? game::NO_ENTITY
                                         : static_cast<game::EntityId>(event.subject));
        });
}

} // namespace stok
