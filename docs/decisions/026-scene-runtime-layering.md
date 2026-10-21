# 026 - `scene` stays core-only, `runtime` is the glue

Decision: `scene` (EnTT world, components as plain data referencing assets by GUID, transforms, reflection, serialization) includes only `core`; a new module `runtime` (may include core, platform, gpu, render, asset, scene) wires the world to the engine (render extraction, GUID to `ModelRef` resolution). EnTT is a public dependency of `stok_engine`.
Why: keeps rule 6 intact (the renderer never sees ECS headers, `scene` never sees `asset`) and lets physics/audio/script depend on `core` only. Rejected: `scene` depending on `asset`/`render` (breaks the dependency direction).
Consequence: `Guid` moved to `stok/core/guid.hpp`; `tools/check_deps.py` has a `runtime` row; systems iterate `entt::registry` views, so the EnTT version is pinned in vcpkg.json.
