# 049 Physics queries return plain structs; surfaces are per-body names resolved to indices

- Queries (`raycast`, `raycastAll`, `sphereCast`, `overlapSphere`, `overlapBox`) are const methods of PhysicsWorld taking a `PhysicsQueryFilter` (layer bitmask + one ignored body); results are `PhysicsHit` with position, unit normal facing the query, distance, surface index and the body's userData. No Jolt type leaks.
- A surface is a name from `PhysicsConfig::surfaces` ("default" first) stored as a byte per body. Per-triangle or per-sub-shape surfaces wait until mesh shapes exist; a game maps the surface name to footstep/impact assets itself.
- Invalid input (non-finite, zero direction, maxDistance or radius <= 0) returns no hit instead of asserting; such calls are not counted in `physics.queries`.
