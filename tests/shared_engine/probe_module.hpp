#pragma once

// A stand-in for a game module (Task 8.1, decision 060): a second DLL built against the public engine headers only. The tests in
// tests/core/shared_engine_tests.cpp call it to prove the engine's state exists once per process, whichever binary asks for it.

#include "stok/core/cvar.hpp"
#include "stok/core/event_bus.hpp"
#include "stok/scene/reflection.hpp"
#include "stok/scene/world.hpp"

#include <cstdint>
#include <string>
#include <vector>

#ifdef PROBE_MODULE_BUILD
#define PROBE_API __declspec(dllexport)
#else
#define PROBE_API __declspec(dllimport)
#endif

struct ProbeComponent {
    int value = 0;
};

struct ProbeEvent {
    int payload = 0;
};

PROBE_API void probeAddComponent(entt::registry &registry, entt::entity entity, int value);
PROBE_API int probeCountComponents(const entt::registry &registry);
PROBE_API void probeRegisterReflection(stok::TypeRegistry &registry);
PROBE_API const void *probeCVarRegistryAddress();
PROBE_API int probeReadCVar(const char *name); // the cvar's int value, -1 if there is no such int cvar
PROBE_API int64_t probeLogWarnings();          // writes one warning, returns the warning count the log has so far
PROBE_API void probePublish(stok::EventBus &bus, int payload);
PROBE_API void probeSubscribe(stok::EventBus &bus, int *received); // keeps the subscription alive until probeUnsubscribe
PROBE_API void probeUnsubscribe();
PROBE_API std::string probeMakeString();                // allocated in the probe, freed by the caller
PROBE_API void probeAppend(std::vector<int> &values);   // allocated in the caller, grown (and reallocated) by the probe
