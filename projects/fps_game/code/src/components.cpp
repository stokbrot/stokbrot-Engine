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
    registry.registerComponent<Mover>("fps_game.Mover")
        .field("velocity", &Mover::velocity).tooltip("Meters per second");
}

} // namespace fps_game
