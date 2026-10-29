#include "fps_game/level.hpp"

#include "fps_game/components.hpp"
#include "fps_game/data.hpp"

#include "stok/game/gameplay.hpp"
#include "stok/scene/components.hpp"

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

// Enemy AI (Task 9.9, decision 075): patrol -> investigate -> chase -> attack / cover -> dead. Engine surface used: the gameplay façade (position,
// rotation, raycast, navMoveTo / navStop, sound, anim parameters, emit, after, data) and the components of the scene.

namespace fps_game {

namespace {

namespace game = stok::game;

enum EnemyState : int { Patrol = 0, Investigate = 1, Chase = 2, Attack = 3, Cover = 4, Dead = 5 };
// stok::NavAgent::state
constexpr int NAV_MOVING = 1;

constexpr float ARRIVE_DISTANCE = 0.6f; // planar metres at which a waypoint or a search spot counts as reached
constexpr float CHEST_HEIGHT = 1.2f;    // where the player is aimed at (above the feet)
constexpr float SIGHT_SLACK = 0.5f;     // a ray that stops this close to the player's chest still saw the player

float randomSigned(uint32_t &state) {
    state = state * 1664525u + 1013904223u;
    return static_cast<float>(state >> 8) / static_cast<float>(1u << 23) - 1.0f;
}

float yawOf(const glm::quat &rotation) {
    const glm::vec3 forward = rotation * glm::vec3(0.0f, 0.0f, -1.0f);
    return std::atan2(-forward.x, -forward.z);
}

float planarDistance(const glm::vec3 &a, const glm::vec3 &b) {
    return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.z - b.z) * (a.z - b.z));
}

// Turns the enemy towards a horizontal direction by at most `turnRate * dt`
void faceToward(stok::World &world, game::EntityId self, const glm::vec3 &direction, float turnRate, float dt) {
    if (direction.x * direction.x + direction.z * direction.z < 1e-6f) {
        return;
    }
    const float current = yawOf(game::rotation(world, self));
    const float wanted = std::atan2(-direction.x, -direction.z);
    float delta = std::fmod(wanted - current + 3.14159265f, 6.28318531f);
    if (delta < 0.0f) {
        delta += 6.28318531f;
    }
    delta -= 3.14159265f;
    const float step = std::clamp(delta, -turnRate * dt, turnRate * dt);
    game::setRotation(world, self, glm::angleAxis(current + step, glm::vec3(0.0f, 1.0f, 0.0f)));
}

struct Context {
    stok::World &world;
    const EnemyData &data;
    game::EntityId player;
    glm::vec3 playerPosition;
    int playerShots;
    float dt;
};

bool playerAlive(stok::World &world, game::EntityId player) {
    const Health *health = world.registry().try_get<Health>(static_cast<stok::Entity>(player));
    return !health || health->current > 0.0f;
}

// True when nothing solid is between `from` and the player's chest (the player's own capsule does not count as solid)
bool lineOfSight(const Context &c, game::EntityId self, const glm::vec3 &from) {
    const glm::vec3 target = c.playerPosition + glm::vec3(0.0f, CHEST_HEIGHT, 0.0f);
    const glm::vec3 delta = target - from;
    const float distance = glm::length(delta);
    if (distance < 1e-3f) {
        return true;
    }
    const auto hit = game::raycast(c.world, from, delta / distance, distance, self);
    return !hit || hit->entity == c.player || hit->distance >= distance - SIGHT_SLACK;
}

bool seesPlayer(const Context &c, game::EntityId self, const glm::vec3 &position, bool needCone) {
    const glm::vec3 eye = position + glm::vec3(0.0f, c.data.eyeHeight, 0.0f);
    const glm::vec3 delta = c.playerPosition + glm::vec3(0.0f, CHEST_HEIGHT, 0.0f) - eye;
    const float distance = glm::length(delta);
    if (distance > c.data.viewDistance) {
        return false;
    }
    if (needCone && distance > 1e-3f) {
        const glm::vec3 forward = game::rotation(c.world, self) * glm::vec3(0.0f, 0.0f, -1.0f);
        if (glm::dot(forward, delta / distance) < std::cos(c.data.viewHalfAngle)) {
            return false;
        }
    }
    return lineOfSight(c, self, eye);
}

std::vector<std::pair<int, game::EntityId>> routeOf(stok::World &world, const std::string &route, std::vector<float> &waits) {
    std::vector<std::pair<int, game::EntityId>> stops;
    for (const stok::Entity entity : world.registry().view<Waypoint, stok::Transform>()) {
        const Waypoint &waypoint = world.registry().get<Waypoint>(entity);
        if (waypoint.route == route) {
            stops.emplace_back(waypoint.order, static_cast<game::EntityId>(entity));
        }
    }
    std::sort(stops.begin(), stops.end());
    waits.clear();
    for (const auto &stop : stops) {
        waits.push_back(world.registry().get<Waypoint>(static_cast<stok::Entity>(stop.second)).wait);
    }
    return stops;
}

void goTo(stok::World &world, Enemy &enemy, game::EntityId self, const glm::vec3 &target, float speed) {
    game::navMoveTo(world, self, target, speed);
    enemy.issued = true;
}

void enter(stok::World &world, Enemy &enemy, game::EntityId self, EnemyState state) {
    enemy.state = state;
    enemy.issued = false;
    enemy.searching = false;
    enemy.timer = 0.0f;
    enemy.repath = 0.0f;
    if (state == Attack) {
        game::navStop(world, self);
    }
}

void die(stok::World &world, const EnemyData &data, Enemy &enemy, game::EntityId self) {
    enemy.state = Dead;
    game::navStop(world, self);
    world.registry().remove<stok::NavAgent>(static_cast<stok::Entity>(self));
    world.registry().remove<stok::CharacterController>(static_cast<stok::Entity>(self)); // the body goes: a corpse does not block shots or movement
    game::triggerAnim(world, self, "die");
    game::ragdoll(world, self); // Task 13.4: the corpse falls as a ragdoll (the capsule above is gone); the die clip is the fallback without physics
    game::emit(world, "enemy.died", self);
    enemy.timer = data.corpseSeconds; // the corpse stays this long (a timer would outlive a loaded save)
}

void shoot(const Context &c, Enemy &enemy, game::EntityId self, const glm::vec3 &position) {
    const glm::vec3 eye = position + glm::vec3(0.0f, c.data.eyeHeight, 0.0f);
    glm::vec3 direction = glm::normalize(c.playerPosition + glm::vec3(0.0f, CHEST_HEIGHT, 0.0f) - eye);
    const glm::vec3 right = glm::normalize(glm::cross(direction, glm::vec3(0.0f, 1.0f, 0.0f)));
    const glm::vec3 up = glm::cross(right, direction);
    const float spread = std::tan(c.data.aimError);
    direction = glm::normalize(direction + right * (randomSigned(enemy.seed) * spread) + up * (randomSigned(enemy.seed) * spread));
    ++enemy.shots;
    game::playSound(c.world, "enemy.fire", eye);
    game::triggerAnim(c.world, self, "shoot");
    const auto hit = game::raycast(c.world, eye, direction, c.data.viewDistance * 2.0f, self);
    if (!hit || hit->entity != c.player) {
        return;
    }
    ++enemy.hits;
    if (Health *health = c.world.registry().try_get<Health>(static_cast<stok::Entity>(c.player))) {
        const bool wasAlive = health->current > 0.0f;
        health->current -= c.data.damage;
        game::emit(c.world, "player.hit", self);
        if (wasAlive && health->current <= 0.0f) {
            game::emit(c.world, "entity.died", c.player);
        }
    }
}

// A cover point the player cannot see, the nearest to the enemy; NO_ENTITY if there is none
game::EntityId pickCover(const Context &c, game::EntityId self, const glm::vec3 &position) {
    game::EntityId best = game::NO_ENTITY;
    float bestDistance = 1e30f;
    for (const stok::Entity entity : c.world.registry().view<CoverPoint, stok::Transform>()) {
        const glm::vec3 spot = c.world.registry().get<stok::Transform>(entity).position;
        if (lineOfSight(c, self, spot + glm::vec3(0.0f, c.data.eyeHeight, 0.0f))) {
            continue; // the player would see the enemy there
        }
        const float distance = glm::length(spot - position);
        if (distance < bestDistance) {
            bestDistance = distance;
            best = static_cast<game::EntityId>(entity);
        }
    }
    return best;
}

void updateEnemy(const Context &c, stok::Entity entity, Enemy &enemy, const Health *health) {
    const game::EntityId self = static_cast<game::EntityId>(entity);
    if (enemy.state == Dead) {
        enemy.timer -= c.dt;
        if (enemy.timer <= 0.0f) {
            game::destroy(c.world, self);
        }
        return;
    }
    if (enemy.dormant) {
        return;
    }
    if (health && health->current <= 0.0f) {
        die(c.world, c.data, enemy, self);
        return;
    }
    const glm::vec3 position = game::position(c.world, self);
    const stok::NavAgent *nav = c.world.registry().try_get<stok::NavAgent>(entity);
    const float dt = c.dt;
    enemy.timer = std::max(enemy.timer - dt, 0.0f);
    enemy.fireCooldown = std::max(enemy.fireCooldown - dt, 0.0f);
    enemy.repath = std::max(enemy.repath - dt, 0.0f);

    const bool playerThere = c.player != game::NO_ENTITY && playerAlive(c.world, c.player);
    const bool alerted = enemy.state == Chase || enemy.state == Attack || enemy.state == Cover;
    enemy.sees = playerThere && seesPlayer(c, self, position, !alerted);
    if (enemy.sees) {
        enemy.lastKnown = c.playerPosition;
        enemy.hasLastKnown = true;
        enemy.sinceSeen = 0.0f;
    } else {
        enemy.sinceSeen += dt;
    }
    // hearing: a shot of the player within the radius, and being hurt, point the enemy at the player
    if (playerThere && c.playerShots > enemy.heardShots) {
        enemy.heardShots = c.playerShots;
        if (glm::length(c.playerPosition - position) <= c.data.hearingRadius) {
            enemy.lastKnown = c.playerPosition;
            enemy.hasLastKnown = true;
            if (enemy.state == Patrol) {
                enter(c.world, enemy, self, Investigate);
            }
        }
    }
    if (health) {
        if (enemy.lastHealth >= 0.0f && health->current < enemy.lastHealth && playerThere && !alerted) {
            enemy.lastKnown = c.playerPosition;
            enemy.hasLastKnown = true;
            enter(c.world, enemy, self, Investigate);
        }
        enemy.lastHealth = health->current;
    }
    if (enemy.sees && (enemy.state == Patrol || enemy.state == Investigate)) {
        enter(c.world, enemy, self, Chase);
    }

    glm::vec3 faceDirection = nav ? nav->velocity : glm::vec3(0.0f);
    switch (enemy.state) {
    case Patrol: {
        std::vector<float> waits;
        const auto stops = routeOf(c.world, enemy.route, waits);
        if (stops.empty() || enemy.timer > 0.0f) {
            break;
        }
        enemy.waypoint = enemy.waypoint % static_cast<int>(stops.size());
        const glm::vec3 goal = game::position(c.world, stops[static_cast<size_t>(enemy.waypoint)].second);
        const bool reached = planarDistance(position, goal) < ARRIVE_DISTANCE || (enemy.issued && nav && nav->state == 2);
        if (reached) {
            enemy.timer = waits[static_cast<size_t>(enemy.waypoint)];
            enemy.waypoint = (enemy.waypoint + 1) % static_cast<int>(stops.size());
            enemy.issued = false;
            game::navStop(c.world, self);
        } else if (!enemy.issued || (nav && !nav->moveRequested && nav->state != NAV_MOVING)) {
            goTo(c.world, enemy, self, goal, c.data.patrolSpeed);
        }
        break;
    }
    case Investigate: {
        if (!enemy.hasLastKnown) {
            enter(c.world, enemy, self, Patrol);
            break;
        }
        if (enemy.searching) { // looking around where the player was last known
            if (enemy.timer <= 0.0f) {
                enter(c.world, enemy, self, Patrol);
            }
            break;
        }
        if (planarDistance(position, enemy.lastKnown) < ARRIVE_DISTANCE || (enemy.issued && nav && nav->state == 2)) {
            enemy.searching = true;
            enemy.timer = c.data.searchTime;
            enemy.issued = false;
            game::navStop(c.world, self);
            break;
        }
        if (!enemy.issued) {
            goTo(c.world, enemy, self, enemy.lastKnown, c.data.chaseSpeed);
        }
        break;
    }
    case Chase: {
        if (enemy.sees && glm::length(c.playerPosition - position) <= c.data.attackRange) {
            enter(c.world, enemy, self, Attack);
            enemy.fireCooldown = std::max(enemy.fireCooldown, c.data.reactionTime);
            break;
        }
        if (!enemy.sees && enemy.sinceSeen > c.data.loseSightTime) {
            enter(c.world, enemy, self, Investigate);
            break;
        }
        if (enemy.repath <= 0.0f && enemy.hasLastKnown) {
            goTo(c.world, enemy, self, enemy.lastKnown, c.data.chaseSpeed);
            enemy.repath = c.data.repathInterval;
        }
        break;
    }
    case Attack: {
        const glm::vec3 toPlayer = c.playerPosition - position;
        faceDirection = toPlayer;
        if (!playerThere) {
            enter(c.world, enemy, self, Patrol);
            break;
        }
        if (!enemy.sees || glm::length(toPlayer) > c.data.attackRange) {
            enter(c.world, enemy, self, Chase);
            break;
        }
        if (health && !enemy.coverUsed && health->current < c.data.coverBelow * health->max) {
            enemy.coverUsed = true;
            const game::EntityId cover = pickCover(c, self, position);
            if (cover != game::NO_ENTITY) {
                enter(c.world, enemy, self, Cover);
                enemy.coverSpot = game::position(c.world, cover);
                goTo(c.world, enemy, self, enemy.coverSpot, c.data.chaseSpeed);
                break;
            }
        }
        // faces the player; shoots once it looks at the player
        const float aimed = std::cos(yawOf(game::rotation(c.world, self)) - std::atan2(-toPlayer.x, -toPlayer.z));
        if (enemy.fireCooldown <= 0.0f && aimed > 0.95f) {
            enemy.fireCooldown += 1.0f / std::max(c.data.fireRate, 0.1f);
            shoot(c, enemy, self, position);
        }
        break;
    }
    case Cover: {
        if (enemy.searching) { // sitting in cover; then fight again
            if (enemy.timer <= 0.0f) {
                enter(c.world, enemy, self, Chase);
            }
        } else if (planarDistance(position, enemy.coverSpot) < ARRIVE_DISTANCE || (enemy.issued && nav && nav->state == 2)) {
            enemy.searching = true;
            enemy.timer = c.data.coverTime;
            enemy.issued = false;
            game::navStop(c.world, self);
        }
        break;
    }
    case Dead:
        break;
    }
    if (enemy.state != Dead) {
        faceToward(c.world, self, faceDirection, c.data.turnRate, dt);
        const float speed = nav ? std::sqrt(nav->velocity.x * nav->velocity.x + nav->velocity.z * nav->velocity.z) : 0.0f;
        game::setAnimFloat(c.world, self, "speed", speed);
    }
}

} // namespace

void registerEnemySystems(stok::SystemRegistrar &systems) {
    systems.add(stok::Stage::PostSimulation, "enemy_ai", [](stok::World &world, const stok::StageContext &context) {
        const EnemyData *data = game::data<EnemyData>(world, "enemy");
        if (!data) {
            return;
        }
        game::EntityId player = game::NO_ENTITY;
        int playerShots = 0;
        for (const stok::Entity entity : world.registry().view<stok::CharacterController>()) {
            if (world.registry().get<stok::CharacterController>(entity).playerControlled) {
                player = static_cast<game::EntityId>(entity);
                if (const Weapon *weapon = world.registry().try_get<Weapon>(entity)) {
                    playerShots = weapon->shots;
                }
                break;
            }
        }
        const Context c{world, *data, player, player == game::NO_ENTITY ? glm::vec3(0.0f) : game::position(world, player), playerShots,
                        static_cast<float>(context.dt)};
        std::vector<stok::Entity> enemies;
        for (const stok::Entity entity : world.registry().view<Enemy>()) {
            enemies.push_back(entity);
        }
        for (const stok::Entity entity : enemies) {
            updateEnemy(c, entity, world.registry().get<Enemy>(entity), world.registry().try_get<Health>(entity));
        }
    });
}

} // namespace fps_game
