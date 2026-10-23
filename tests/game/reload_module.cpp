#include "stok/game/game_module.hpp"

#include <cstdint>

// Two builds of one module for the hot reload tests (Task 8.3): RELOAD_VARIANT 1 and 2 are "the module before and after an edit".
// Variant 2 drops the field `legacy`, adds `bonus` and its system adds 10 to `value` per tick, variant 1 adds 1.
//   reload_probe.Counter { value, legacy }            (1)
//   reload_probe.Counter { value, bonus }             (2)

namespace {

struct Counter {
    int64_t value = 0;
#if RELOAD_VARIANT == 1
    float legacy = 1.0f;
#else
    float bonus = 5.0f;
#endif
};

void registerTypes(stok::TypeRegistry &types) {
    types.registerComponent<Counter>("reload_probe.Counter")
        .field("value", &Counter::value)
#if RELOAD_VARIANT == 1
        .field("legacy", &Counter::legacy);
#else
        .field("bonus", &Counter::bonus);
#endif
}

void registerSystems(stok::SystemRegistrar &systems) {
    systems.add(stok::Stage::PostSimulation, "count", [](stok::World &world, const stok::StageContext &) {
        for (const stok::Entity entity : world.registry().view<Counter>()) {
            world.registry().get<Counter>(entity).value += RELOAD_VARIANT == 1 ? 1 : 10;
        }
    });
}

} // namespace

STOK_DEFINE_GAME_MODULE("reload_probe", registerTypes, registerSystems, nullptr)
