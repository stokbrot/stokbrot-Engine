#include "fps_game/data.hpp"

namespace fps_game {

void registerData(stok::TypeRegistry &registry) {
    stok::registerStruct<Tuning>(registry, "fps_game.Tuning")
        .field("playerSpeed", &Tuning::playerSpeed).range(0.0, 50.0)
        .field("jumpHeight", &Tuning::jumpHeight).range(0.0, 10.0)
        .field("maxHealth", &Tuning::maxHealth).range(1.0, 10000.0);
    stok::registerStruct<SpawnWave>(registry, "fps_game.SpawnWave")
        .field("enemy", &SpawnWave::enemy)
        .field("count", &SpawnWave::count).range(1, 1000)
        .field("delay", &SpawnWave::delay).range(0.0, 3600.0);
    stok::registerStruct<SpawnTable>(registry, "fps_game.SpawnTable")
        .field("interval", &SpawnTable::interval).range(0.1, 3600.0)
        .structList("waves", &SpawnTable::waves, "fps_game.SpawnWave");
    stok::registerStruct<AlarmStep>(registry, "fps_game.AlarmStep")
        .field("at", &AlarmStep::at).range(0.0, 3600.0)
        .field("sound", &AlarmStep::sound)
        .field("event", &AlarmStep::event)
        .field("target", &AlarmStep::target);
    stok::registerStruct<HudText>(registry, "fps_game.HudText")
        .field("objective", &HudText::objective)
        .field("ammo", &HudText::ammo);
    stok::registerStruct<AlarmSequence>(registry, "fps_game.AlarmSequence")
        .structList("steps", &AlarmSequence::steps, "fps_game.AlarmStep");
}

} // namespace fps_game
