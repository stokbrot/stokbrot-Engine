# 048 Jolt 5.6.0 sits behind PhysicsWorld, single-threaded, with a layer matrix of our own

- vcpkg `joltphysics` (5.6.0, pinned by the baseline) is linked PRIVATE into stok_engine; `stok/physics/physics_world.hpp` has no Jolt type. It is a DLL on x64-windows (copied next to the exes by vcpkg like SDL3).
- One job system thread (`JobSystemSingleThreaded`): bit-identical results for the same calls (tested), at the price of no multithreaded stepping. Revisit with Phase 10 numbers.
- Layers are named, at most 16, with a symmetric collide matrix; "static" layers map to Jolt's non-moving broad phase layer, all others to the moving one. Static bodies must be in static layers and moving bodies in moving ones (checked).
- Rejected: exposing Jolt's ObjectLayer/BodyID types (leaks the dependency into game modules), a JSON layer file (code config is enough until a project needs it).
