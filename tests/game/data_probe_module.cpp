#include "stok/game/data_store.hpp"
#include "stok/game/game_module.hpp"

#include <cstdint>
#include <string>

// A game module for the data reload smoke test (Task 8.5): one data struct and one component whose value follows the data file, every tick.
//   project://data/tuning.json   { "$type": "data_probe.Tuning", "speed": 7 }   ->   data_probe.Counter.value == 7

namespace {

struct Tuning {
    float speed = 1.0f;
    std::string label = "none";
};

struct Counter {
    int64_t value = 0;
};

void registerTypes(stok::TypeRegistry &types) {
    stok::registerStruct<Tuning>(types, "data_probe.Tuning").field("speed", &Tuning::speed).range(0.0, 1000.0).field("label", &Tuning::label);
    types.registerComponent<Counter>("data_probe.Counter").field("value", &Counter::value);
}

void registerSystems(stok::SystemRegistrar &systems) {
    systems.add(stok::Stage::PostSimulation, "follow_tuning", [](stok::World &world, const stok::StageContext &) {
        const stok::DataStore *store = stok::dataStore(world);
        const Tuning *tuning = store ? store->get<Tuning>("tuning") : nullptr;
        if (!tuning) {
            return;
        }
        for (const stok::Entity entity : world.registry().view<Counter>()) {
            world.registry().get<Counter>(entity).value = static_cast<int64_t>(tuning->speed);
        }
    });
}

} // namespace

STOK_DEFINE_GAME_MODULE("data_probe", registerTypes, registerSystems, nullptr)
