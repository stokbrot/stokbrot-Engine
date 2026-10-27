#include "stok/game/game_module.hpp"
#include "stok/scene/reflection.hpp"
#include "stok/scene/world.hpp"

// The game module of {{name}} (public engine headers only). One component and one system to start from.

namespace {

struct Spin {
    float degreesPerSecond = 90.0f;
    float angle = 0.0f; // degrees turned so far
};

void registerTypes(stok::TypeRegistry &types) {
    types.registerComponent<Spin>("{{ident}}.Spin")
        .field("degreesPerSecond", &Spin::degreesPerSecond)
        .range(-720.0, 720.0)
        .tooltip("Turn speed")
        .field("angle", &Spin::angle)
        .tooltip("Degrees turned so far");
}

void registerSystems(stok::SystemRegistrar &systems) {
    systems.add(stok::Stage::PostSimulation, "spin", [](stok::World &world, const stok::StageContext &context) {
        for (const stok::Entity entity : world.registry().view<Spin>()) {
            Spin &spin = world.registry().get<Spin>(entity);
            spin.angle += spin.degreesPerSecond * static_cast<float>(context.dt);
        }
    });
}

} // namespace

STOK_DEFINE_GAME_MODULE("{{ident}}", registerTypes, registerSystems, nullptr)
