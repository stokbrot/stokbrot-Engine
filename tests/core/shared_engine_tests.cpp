#include "shared_engine/probe_module.hpp"

#include "stok/core/cvar.hpp"
#include "stok/core/log.hpp"

#include <doctest/doctest.h>

// Task 8.1 (decision 060): the engine is a DLL and a game module is a second one. Everything below goes through the probe DLL
// (tests/shared_engine) and checks that both binaries see the same engine state, not two copies.

TEST_CASE("SharedEngine: a component added by another DLL is the same component type here") {
    stok::World world;
    const stok::Entity a = world.create();
    const stok::Entity b = world.create();

    probeAddComponent(world.registry(), a, 7);
    world.registry().emplace<ProbeComponent>(b, ProbeComponent{9});

    CHECK(world.registry().all_of<ProbeComponent>(a));
    CHECK(world.registry().get<ProbeComponent>(a).value == 7);
    CHECK(probeCountComponents(world.registry()) == 2); // the DLL sees the one added here too

    world.destroy(a);
    CHECK(probeCountComponents(world.registry()) == 1);
}

TEST_CASE("SharedEngine: reflection registered by another DLL works on entities from here") {
    stok::World world;
    stok::TypeRegistry types;
    probeRegisterReflection(types);
    REQUIRE(types.errors().empty());

    const stok::Entity e = world.create();
    const stok::ComponentInfo *info = types.find("probe.Component");
    REQUIRE(info != nullptr);
    info->add(world.registry(), e);

    std::string error;
    CHECK(types.setField(world.registry(), e, "probe.Component", "value", int64_t{12}, &error));
    CHECK(world.registry().get<ProbeComponent>(e).value == 12);
    CHECK_FALSE(types.setField(world.registry(), e, "probe.Component", "value", int64_t{5000}, &error)); // outside the range
    CHECK(world.registry().get<ProbeComponent>(e).value == 12);
}

TEST_CASE("SharedEngine: cvars are one registry") {
    CHECK(probeCVarRegistryAddress() == &stok::CVarRegistry::global());

    auto cvar = stok::CVarRegistry::global().add<int64_t>("test.shared_engine_value", 41, "Shared engine test value");
    REQUIRE(cvar.valid());
    CHECK(probeReadCVar("test.shared_engine_value") == 41);
    CHECK(cvar.set(42, nullptr));
    CHECK(probeReadCVar("test.shared_engine_value") == 42);
    CHECK(probeReadCVar("test.no_such_cvar") == -1);
}

TEST_CASE("SharedEngine: the log counts lines written from either side") {
    const int64_t before = stok::logCounts().warnings;
    const int64_t reported = probeLogWarnings();
    CHECK(reported == before + 1);
    CHECK(stok::logCounts().warnings == before + 1);
}

TEST_CASE("SharedEngine: events cross the DLL boundary in both directions") {
    stok::World world;
    int received = 0;
    probeSubscribe(world.events(), &received);
    world.events().publish(ProbeEvent{3}); // published here, handled in the DLL
    CHECK(received == 3);
    probePublish(world.events(), 4); // published in the DLL, handled in the DLL
    CHECK(received == 7);
    probeUnsubscribe();
    world.events().publish(ProbeEvent{100});
    CHECK(received == 7);

    int local = 0;
    auto sub = world.events().subscribe<ProbeEvent>([&](const ProbeEvent &e) { local += e.payload; });
    probePublish(world.events(), 5); // published in the DLL, handled here
    CHECK(local == 5);
}

TEST_CASE("SharedEngine: memory allocated on one side can be freed on the other") {
    {
        std::string text = probeMakeString();
        CHECK(text.size() == 200);
    } // freed here, allocated in the DLL

    std::vector<int> values;
    values.reserve(4);
    probeAppend(values); // reallocated inside the DLL, freed here
    CHECK(values.size() == 1000);
    CHECK(values.back() == 999);
    values.clear();
    values.shrink_to_fit();
}
