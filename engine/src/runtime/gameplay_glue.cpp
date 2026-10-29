#include "stok/runtime/gameplay_glue.hpp"

#include "stok/core/log.hpp"
#include "stok/core/vfs.hpp"
#include "stok/scene/components.hpp"
#include "stok/scene/reflection.hpp"
#include "stok/scene/serialization.hpp"

#include <utility>

namespace stok {

namespace {

STOK_DEFINE_LOG_CATEGORY(GameplayGlueLog, "gameplay")

// Task 13.3d (decision 124): the physics functions of the facade. Bodies carry their entity id as user data.
void connectPhysicsBackend(game::Gameplay &gameplay, PhysicsRuntime &runtime, PlayerRuntime *player) {
    PhysicsRuntime *rt = &runtime;
    World *world = &gameplay.world();
    const auto entityOf = [](game::EntityId id) { return static_cast<Entity>(id); };
    const auto alive = [world, entityOf](game::EntityId id) { return id != game::NO_ENTITY && world->registry().valid(entityOf(id)); };
    const auto bodyOf = [rt, player, entityOf](game::EntityId id) {
        PhysicsBodyId body = rt->bodyOf(entityOf(id));
        return body.valid() || !player ? body : player->characterBodyOf(entityOf(id));
    };
    const auto entityOfBody = [rt, world](PhysicsBodyId body) {
        const uint64_t data = rt->physics() ? rt->physics()->userData(body) : 0;
        const Entity entity = static_cast<Entity>(static_cast<uint32_t>(data));
        return world->registry().valid(entity) ? static_cast<game::EntityId>(entity) : game::NO_ENTITY;
    };
    const auto filterOf = [bodyOf](const game::PhysicsQuery &query) {
        PhysicsQueryFilter filter;
        filter.layerMask = query.layerMask;
        if (query.ignore != game::NO_ENTITY) {
            filter.ignore = bodyOf(query.ignore);
        }
        return filter;
    };

    game::PhysicsBackend backend;
    backend.characterState = [player, alive, entityOfBody](game::EntityId id) -> std::optional<game::CharacterInfo> {
        if (!player || !alive(id)) {
            return std::nullopt;
        }
        const auto state = player->characterStateOf(static_cast<Entity>(id));
        if (!state) {
            return std::nullopt;
        }
        game::CharacterInfo info;
        info.ground = static_cast<game::GroundState>(state->ground);
        info.groundNormal = state->groundNormal;
        info.groundEntity = state->groundBody.valid() ? entityOfBody(state->groundBody) : game::NO_ENTITY;
        info.velocity = state->velocity;
        info.position = state->position;
        info.crouched = state->crouched;
        info.height = state->height;
        return info;
    };
    backend.moveCharacter = [player, world, alive](game::EntityId id, const glm::vec3 &velocity) {
        if (!player || !alive(id)) {
            return false;
        }
        const CharacterController *controller = world->registry().try_get<CharacterController>(static_cast<Entity>(id));
        return controller && controller->customMovement && player->setCharacterVelocity(static_cast<Entity>(id), velocity);
    };
    backend.teleport = [rt, player, alive, bodyOf](game::EntityId id, const glm::vec3 &position) {
        if (!alive(id)) {
            return false;
        }
        if (player && player->teleportCharacter(static_cast<Entity>(id), position)) {
            return true;
        }
        const PhysicsBodyId body = bodyOf(id);
        return body.valid() && rt->physics() && rt->physics()->setPosition(body, position);
    };
    backend.setVelocity = [rt, world, player, alive, bodyOf](game::EntityId id, const glm::vec3 &velocity) {
        if (!alive(id)) {
            return false;
        }
        const CharacterController *controller = world->registry().try_get<CharacterController>(static_cast<Entity>(id));
        if (controller) {
            return player && controller->customMovement && player->setCharacterVelocity(static_cast<Entity>(id), velocity);
        }
        const PhysicsBodyId body = bodyOf(id);
        return body.valid() && rt->physics() && rt->physics()->setLinearVelocity(body, velocity);
    };
    backend.velocity = [rt, player, world, alive, bodyOf](game::EntityId id) -> std::optional<glm::vec3> {
        if (!alive(id)) {
            return std::nullopt;
        }
        if (player && world->registry().all_of<CharacterController>(static_cast<Entity>(id))) {
            const auto state = player->characterStateOf(static_cast<Entity>(id));
            return state ? std::optional<glm::vec3>(state->velocity) : std::nullopt;
        }
        const PhysicsBodyId body = bodyOf(id);
        return body.valid() && rt->physics() ? std::optional<glm::vec3>(rt->physics()->linearVelocity(body)) : std::nullopt;
    };
    backend.addImpulse = [rt, alive, bodyOf](game::EntityId id, const glm::vec3 &impulse) {
        const PhysicsBodyId body = alive(id) ? bodyOf(id) : PhysicsBodyId{};
        return body.valid() && rt->physics() && rt->physics()->addImpulse(body, impulse);
    };
    backend.addForce = [rt, alive, bodyOf](game::EntityId id, const glm::vec3 &force) {
        const PhysicsBodyId body = alive(id) ? bodyOf(id) : PhysicsBodyId{};
        return body.valid() && rt->physics() && rt->physics()->addForce(body, force);
    };
    backend.sphereCast = [rt, filterOf, entityOfBody](const glm::vec3 &origin, float radius, const glm::vec3 &direction, float maxDistance,
                                                      const game::PhysicsQuery &query) -> std::optional<game::QueryHit> {
        if (!rt->physics()) {
            return std::nullopt;
        }
        const auto hit = rt->physics()->sphereCast(origin, radius, direction, maxDistance, filterOf(query));
        if (!hit) {
            return std::nullopt;
        }
        return game::QueryHit{entityOfBody(hit->body), hit->position, hit->normal, hit->distance};
    };
    backend.overlapSphere = [rt, filterOf, entityOfBody](const glm::vec3 &center, float radius, const game::PhysicsQuery &query) {
        std::vector<game::EntityId> out;
        if (rt->physics()) {
            for (const PhysicsBodyId body : rt->physics()->overlapSphere(center, radius, filterOf(query))) {
                if (const game::EntityId e = entityOfBody(body); e != game::NO_ENTITY) {
                    out.push_back(e);
                }
            }
        }
        return out;
    };
    backend.overlapBox = [rt, filterOf, entityOfBody](const glm::vec3 &center, const glm::vec3 &half, const glm::quat &rotation, const game::PhysicsQuery &query) {
        std::vector<game::EntityId> out;
        if (rt->physics()) {
            for (const PhysicsBodyId body : rt->physics()->overlapBox(center, half, rotation, filterOf(query))) {
                if (const game::EntityId e = entityOfBody(body); e != game::NO_ENTITY) {
                    out.push_back(e);
                }
            }
        }
        return out;
    };
    backend.raycastAll = [rt, filterOf, entityOfBody](const glm::vec3 &origin, const glm::vec3 &direction, float maxDistance, const game::PhysicsQuery &query) {
        std::vector<game::QueryHit> out;
        if (rt->physics()) {
            for (const PhysicsHit &hit : rt->physics()->raycastAll(origin, direction, maxDistance, filterOf(query))) {
                out.push_back({entityOfBody(hit.body), hit.position, hit.normal, hit.distance});
            }
        }
        return out;
    };
    gameplay.setPhysicsBackend(std::move(backend));
}

} // namespace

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
    if (physics) {
        connectPhysicsBackend(gameplay, *physics, player);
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

void connectGameplayPrefabs(game::Gameplay &gameplay, World &world, Vfs &vfs, std::function<TypeRegistry *()> types) {
    gameplay.setPrefabBackend([&world, &vfs, types = std::move(types)](std::string_view source, const glm::vec3 &position) -> game::EntityId {
        TypeRegistry *registry = types();
        std::string error;
        const std::optional<std::string> text = vfs.readText(source, &error);
        Entity root = entt::null;
        if (registry == nullptr || !text || !instantiatePrefabFromString(world, *registry, *text, source, entt::null, &root, &error)) {
            STOK_LOG_ERROR(GameplayGlueLog, "spawnPrefab {}: {}", source, registry == nullptr ? "no component registry yet" : error);
            return game::NO_ENTITY;
        }
        world.registry().get<Transform>(root).position = position;
        return static_cast<game::EntityId>(root);
    });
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
