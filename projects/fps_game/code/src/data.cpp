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
    stok::registerStruct<ObjectiveData>(registry, "fps_game.ObjectiveData")
        .field("findPanel", &ObjectiveData::findPanel)
        .field("survive", &ObjectiveData::survive)
        .field("exit", &ObjectiveData::exit)
        .field("done", &ObjectiveData::done);
    stok::registerStruct<HudText>(registry, "fps_game.HudText")
        .field("objective", &HudText::objective)
        .field("ammo", &HudText::ammo);
    stok::registerStruct<WeaponData>(registry, "fps_game.WeaponData")
        .field("damage", &WeaponData::damage).range(0.0, 10000.0)
        .field("fireRate", &WeaponData::fireRate).range(0.1, 100.0)
        .field("magazine", &WeaponData::magazine).range(1, 1000)
        .field("reserve", &WeaponData::reserve).range(0, 10000)
        .field("reloadTime", &WeaponData::reloadTime).range(0.0, 60.0)
        .field("range", &WeaponData::range).range(1.0, 10000.0)
        .field("spread", &WeaponData::spread).range(0.0, 1.0)
        .field("recoilPitch", &WeaponData::recoilPitch).range(0.0, 1.0)
        .field("recoilYaw", &WeaponData::recoilYaw).range(0.0, 1.0)
        .field("recoilRecovery", &WeaponData::recoilRecovery).range(0.0, 10.0);
    stok::registerStruct<EnemyData>(registry, "fps_game.EnemyData")
        .field("patrolSpeed", &EnemyData::patrolSpeed).range(0.0, 50.0)
        .field("chaseSpeed", &EnemyData::chaseSpeed).range(0.0, 50.0)
        .field("viewDistance", &EnemyData::viewDistance).range(0.0, 1000.0)
        .field("viewHalfAngle", &EnemyData::viewHalfAngle).range(0.0, 3.2)
        .field("eyeHeight", &EnemyData::eyeHeight).range(0.0, 5.0)
        .field("hearingRadius", &EnemyData::hearingRadius).range(0.0, 1000.0)
        .field("loseSightTime", &EnemyData::loseSightTime).range(0.0, 600.0)
        .field("searchTime", &EnemyData::searchTime).range(0.0, 600.0)
        .field("attackRange", &EnemyData::attackRange).range(0.0, 1000.0)
        .field("fireRate", &EnemyData::fireRate).range(0.1, 100.0)
        .field("damage", &EnemyData::damage).range(0.0, 10000.0)
        .field("aimError", &EnemyData::aimError).range(0.0, 1.0)
        .field("reactionTime", &EnemyData::reactionTime).range(0.0, 60.0)
        .field("coverBelow", &EnemyData::coverBelow).range(0.0, 1.0)
        .field("coverTime", &EnemyData::coverTime).range(0.0, 600.0)
        .field("turnRate", &EnemyData::turnRate).range(0.1, 100.0)
        .field("repathInterval", &EnemyData::repathInterval).range(0.05, 60.0)
        .field("corpseSeconds", &EnemyData::corpseSeconds).range(0.0, 600.0);
    stok::registerStruct<AlarmSequence>(registry, "fps_game.AlarmSequence")
        .structList("steps", &AlarmSequence::steps, "fps_game.AlarmStep");
}

} // namespace fps_game
