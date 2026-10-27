#include "stok/game/module_parts.hpp"
#include "stok/scene/reflection.hpp"
#include "stok/scene/world.hpp"

// Spin: the sample component of {{name}} (public engine headers only). Add it to an entity in the Inspector and it turns.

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

stok::ModulePart part{registerTypes, registerSystems};

} // namespace
