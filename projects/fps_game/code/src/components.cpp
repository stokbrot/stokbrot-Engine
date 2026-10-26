#include "fps_game/components.hpp"

namespace fps_game {

void registerComponents(stok::TypeRegistry &registry) {
    registry.registerComponent<Health>("fps_game.Health")
        .field("current", &Health::current).range(0.0, 10000.0).tooltip("Hit points left")
        .field("max", &Health::max).range(1.0, 10000.0).tooltip("Hit points at full health");
    registry.registerComponent<Door>("fps_game.Door")
        .field("open", &Door::open).tooltip("Slides up while true")
        .field("closedY", &Door::closedY).tooltip("Height of the closed door")
        .field("openHeight", &Door::openHeight).range(0.0, 100.0).tooltip("Meters the door slides up")
        .field("speed", &Door::speed).range(0.0, 100.0).tooltip("Meters per second")
        .field("progress", &Door::progress).range(0.0, 100.0).tooltip("Meters opened now");
    registry.registerComponent<Button>("fps_game.Button")
        .field("radius", &Button::radius).range(0.0, 1000.0).step(0.1).tooltip("How close the player must be (meters)")
        .field("event", &Button::event).tooltip("Event emitted on the target when pressed, for example door.open")
        .field("target", &Button::target).tooltip("Name of the entity that receives the event, for example door")
        .field("message", &Button::message).tooltip("Popup text shown after the press")
        .field("prompt", &Button::prompt).tooltip("Text shown while the player is near, for example Press E to use")
        .field("seconds", &Button::seconds).range(0.0, 600.0).step(0.1).tooltip("How long the popup stays (seconds)")
        .field("once", &Button::once).tooltip("Works only the first time")
        .field("sound", &Button::sound).tooltip("Sound event played at the button (empty = silent)")
        .field("presses", &Button::presses).range(0, 1000000).readOnly().tooltip("How often it was used (set by the game)");
    registry.registerComponent<Trigger>("fps_game.Trigger")
        .field("watch", &Trigger::watch).tooltip("Name of the entity that sets it off")
        .field("radius", &Trigger::radius).range(0.0, 1000.0)
        .field("event", &Trigger::event).tooltip("Event emitted once")
        .field("fired", &Trigger::fired);
    registry.registerComponent<RayProbe>("fps_game.RayProbe")
        .field("direction", &RayProbe::direction)
        .field("maxDistance", &RayProbe::maxDistance).range(0.0, 10000.0)
        .field("event", &RayProbe::event).tooltip("Event emitted once with the hit entity as subject")
        .field("done", &RayProbe::done)
        .field("hitName", &RayProbe::hitName)
        .field("hitDistance", &RayProbe::hitDistance)
        .field("hitSurface", &RayProbe::hitSurface);
    registry.registerComponent<Weapon>("fps_game.Weapon")
        .field("initialized", &Weapon::initialized)
        .field("magazine", &Weapon::magazine).range(0, 1000).tooltip("Rounds in the gun")
        .field("reserve", &Weapon::reserve).range(0, 10000).tooltip("Rounds carried")
        .field("cooldown", &Weapon::cooldown)
        .field("reloading", &Weapon::reloading)
        .field("reloadTimer", &Weapon::reloadTimer)
        .field("kickPitch", &Weapon::kickPitch)
        .field("kickYaw", &Weapon::kickYaw)
        .field("hitMarker", &Weapon::hitMarker)
        .field("shots", &Weapon::shots)
        .field("hits", &Weapon::hits)
        .field("kills", &Weapon::kills)
        .field("viewBase", &Weapon::viewBase)
        .field("viewBaseSet", &Weapon::viewBaseSet);
    registry.registerComponent<Enemy>("fps_game.Enemy")
        .field("route", &Enemy::route).tooltip("Waypoint route to patrol")
        .field("group", &Enemy::group).tooltip("Ambush wave name; see data/spawn_table.json")
        .field("dormant", &Enemy::dormant).tooltip("Stands still until its wave is woken")
        .field("state", &Enemy::state).tooltip("0 Patrol, 1 Investigate, 2 Chase, 3 Attack, 4 Cover, 5 Dead")
        .field("waypoint", &Enemy::waypoint)
        .field("timer", &Enemy::timer)
        .field("sinceSeen", &Enemy::sinceSeen)
        .field("fireCooldown", &Enemy::fireCooldown)
        .field("hasLastKnown", &Enemy::hasLastKnown)
        .field("lastKnown", &Enemy::lastKnown)
        .field("searching", &Enemy::searching)
        .field("coverSpot", &Enemy::coverSpot)
        .field("coverUsed", &Enemy::coverUsed)
        .field("heardShots", &Enemy::heardShots)
        .field("lastHealth", &Enemy::lastHealth)
        .field("sees", &Enemy::sees)
        .field("shots", &Enemy::shots)
        .field("hits", &Enemy::hits);
    registry.registerComponent<Waypoint>("fps_game.Waypoint")
        .field("route", &Waypoint::route)
        .field("order", &Waypoint::order)
        .field("wait", &Waypoint::wait).range(0.0, 600.0).tooltip("Seconds an enemy waits here");
    registry.registerComponent<CoverPoint>("fps_game.CoverPoint");
    registry.registerComponent<Mover>("fps_game.Mover")
        .field("velocity", &Mover::velocity).tooltip("Meters per second");
}

} // namespace fps_game
