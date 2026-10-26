#include "fps_game/level.hpp"

#include "fps_game/components.hpp"
#include "fps_game/data.hpp"

#include "stok/game/gameplay.hpp"
#include "stok/scene/components.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>

// The weapon (Task 9.8, decision 074): a hitscan gun on the player entity. Engine surface used: the gameplay façade (actions, look, raycast, sound,
// kickLook, spawn/after/destroy, emit, data, setting), the World and the module API.

namespace fps_game {

namespace {

namespace game = stok::game;

constexpr float HIT_MARKER_SECONDS = 0.15f;
constexpr float FLASH_SECONDS = 0.12f;
constexpr float VIEW_KICK_BACK = 0.06f; // view model: metres it jumps back on a shot
constexpr float VIEW_RELOAD_DIP = 0.18f; // view model: metres it sinks during a reload

// Linear congruential generator in [-1, 1]; the state is in the component so a run (and a save) is repeatable
float randomSigned(uint32_t &state) {
    state = state * 1664525u + 1013904223u;
    return static_cast<float>(state >> 8) / static_cast<float>(1u << 23) - 1.0f;
}

glm::vec3 forwardOf(float yaw, float pitch) {
    return {-std::sin(yaw) * std::cos(pitch), std::sin(pitch), -std::cos(yaw) * std::cos(pitch)};
}

void impactFeedback(stok::World &world, const game::RayHit &hit) {
    game::playSound(world, "impact." + (hit.surface.empty() ? std::string("default") : hit.surface), hit.point);
    const game::EntityId flash = game::spawn(world, "impact_flash", hit.point + hit.normal * 0.05f);
    if (game::alive(world, flash)) {
        stok::LightComponent light;
        light.color = {1.0f, 0.75f, 0.4f};
        light.intensity = 6.0f;
        light.range = 3.0f;
        world.registry().emplace<stok::LightComponent>(static_cast<stok::Entity>(flash), light);
        game::after(world, FLASH_SECONDS, [&world, flash] { game::destroy(world, flash); });
    }
}

void fire(stok::World &world, Weapon &weapon, const WeaponData &data, game::EntityId shooter, const glm::vec3 &origin) {
    --weapon.magazine;
    ++weapon.shots;
    const glm::vec2 look = game::lookAngles(world);
    glm::vec3 direction = forwardOf(look.x, look.y);
    if (data.spread > 0.0f) {
        const glm::vec3 right{std::cos(look.x), 0.0f, -std::sin(look.x)};
        const glm::vec3 up = glm::cross(right, direction);
        direction = glm::normalize(direction + right * (randomSigned(weapon.seed) * std::tan(data.spread)) +
                                   up * (randomSigned(weapon.seed) * std::tan(data.spread)));
    }
    game::playSound(world, "weapon.fire", origin);
    game::spawnEffect(world, "muzzle_flash", origin + direction * 0.6f, direction, 0.1f); // Task 11.6: a short additive burst at the muzzle
    if (const auto hit = game::raycast(world, origin, direction, data.range, shooter)) {
        impactFeedback(world, *hit);
        game::spawnEffect(world, "impact_sparks", hit->point + hit->normal * 0.02f, hit->normal, 0.1f); // Task 11.6: sparks off the surface
        const bool living = game::alive(world, hit->entity) && world.registry().try_get<Health>(static_cast<stok::Entity>(hit->entity)) != nullptr;
        if (!living) {
            game::spawnDecal(world, hit->point, hit->normal, 0.25f); // Task 11.5: a bullet hole stays on walls and floors (a body that moves keeps none)
        }
        if (game::alive(world, hit->entity) && hit->entity != shooter) {
            if (Health *health = world.registry().try_get<Health>(static_cast<stok::Entity>(hit->entity))) {
                const bool wasAlive = health->current > 0.0f;
                health->current -= data.damage;
                ++weapon.hits;
                weapon.hitMarker = HIT_MARKER_SECONDS;
                game::emit(world, "weapon.hit", hit->entity);
                if (wasAlive && health->current <= 0.0f) {
                    ++weapon.kills;
                    game::emit(world, "entity.died", hit->entity);
                }
            }
        }
    }
    // camera kick, scaled by the cvar; what is kicked is remembered so the recovery brings the view back exactly
    const float scale = static_cast<float>(std::atof(game::setting(world, "game.recoil_scale").c_str()));
    const float kickPitch = data.recoilPitch * scale;
    const float kickYaw = randomSigned(weapon.seed) * data.recoilYaw * scale;
    game::kickLook(world, kickYaw, kickPitch);
    weapon.kickPitch += kickPitch;
    weapon.kickYaw += kickYaw;
}

float approachZero(float value, float step) { return std::abs(value) <= step ? 0.0f : value - std::copysign(step, value); }

void updateWeapon(stok::World &world, Weapon &weapon, const WeaponData &data, game::EntityId player, double dtSeconds) {
    const float dt = static_cast<float>(dtSeconds);
    if (!weapon.initialized) {
        weapon.initialized = true;
        weapon.magazine = data.magazine;
        weapon.reserve = data.reserve;
    }
    weapon.cooldown = std::max(weapon.cooldown - dt, -dt); // a held button keeps a steady rate: the leftover of a tick carries over
    weapon.hitMarker = std::max(weapon.hitMarker - dt, 0.0f);

    // recoil recovery: the view returns to where it was aimed
    const float step = data.recoilRecovery * dt;
    const float nextPitch = approachZero(weapon.kickPitch, step);
    const float nextYaw = approachZero(weapon.kickYaw, step);
    if (nextPitch != weapon.kickPitch || nextYaw != weapon.kickYaw) {
        game::kickLook(world, nextYaw - weapon.kickYaw, nextPitch - weapon.kickPitch);
        weapon.kickPitch = nextPitch;
        weapon.kickYaw = nextYaw;
    }

    if (weapon.reloading) {
        weapon.reloadTimer -= dt;
        if (weapon.reloadTimer <= 0.0f) {
            const int take = std::min(data.magazine - weapon.magazine, weapon.reserve);
            weapon.magazine += take;
            weapon.reserve -= take;
            weapon.reloading = false;
            weapon.reloadTimer = 0.0f;
            game::emit(world, "weapon.reloaded", player);
        }
        return; // no shooting while reloading
    }

    const bool wantReload = game::actionPressed(world, "Reload") && weapon.magazine < data.magazine && weapon.reserve > 0;
    const bool pull = game::actionDown(world, "Fire");
    if (wantReload || (pull && weapon.magazine == 0 && weapon.reserve > 0)) {
        weapon.reloading = true;
        weapon.reloadTimer = data.reloadTime;
        game::playSound(world, "weapon.reload", game::position(world, player));
        return;
    }
    if (pull && weapon.cooldown <= 0.0f) {
        weapon.cooldown += 1.0f / std::max(data.fireRate, 0.1f);
        if (weapon.magazine > 0) {
            glm::vec3 origin = game::position(world, player);
            for (const stok::Entity camera : world.registry().view<stok::PlayerCamera, stok::Transform>()) {
                origin = world.registry().get<stok::Transform>(camera).position;
            }
            fire(world, weapon, data, player, origin);
        } else {
            game::playSound(world, "weapon.empty", game::position(world, player));
        }
    }
}

// The view model follows the weapon state: it jumps back with every shot and sinks while reloading (a real mesh and clips come with the level)
void animateViewModel(stok::World &world, Weapon &weapon, const WeaponData &data) {
    const game::EntityId view = game::find(world, "view_model");
    if (!game::alive(world, view)) {
        return;
    }
    if (!weapon.viewBaseSet) {
        weapon.viewBase = game::position(world, view);
        weapon.viewBaseSet = true;
    }
    const float recoilPhase = std::clamp(weapon.cooldown * data.fireRate, 0.0f, 1.0f);
    const float reloadPhase = weapon.reloading && data.reloadTime > 0.0f ? 1.0f - weapon.reloadTimer / data.reloadTime : 0.0f;
    const float dip = weapon.reloading ? std::sin(3.14159265f * std::clamp(reloadPhase, 0.0f, 1.0f)) : 0.0f;
    game::setPosition(world, view, weapon.viewBase + glm::vec3(0.0f, -VIEW_RELOAD_DIP * dip, VIEW_KICK_BACK * recoilPhase));
}

} // namespace

void registerWeaponSystems(stok::SystemRegistrar &systems) {
    systems.add(stok::Stage::PostSimulation, "weapon", [](stok::World &world, const stok::StageContext &context) {
        const WeaponData *data = game::data<WeaponData>(world, "weapon");
        if (!data) {
            return;
        }
        for (const stok::Entity entity : world.registry().view<Weapon>()) {
            Weapon &weapon = world.registry().get<Weapon>(entity);
            updateWeapon(world, weapon, *data, static_cast<game::EntityId>(entity), context.dt);
            animateViewModel(world, weapon, *data);
        }
    });
}

} // namespace fps_game
