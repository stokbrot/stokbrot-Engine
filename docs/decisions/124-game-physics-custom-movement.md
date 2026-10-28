# 124 — Physics in game code: custom movement on the fixed tick

Decision: game code reaches physics only through `stok/game/gameplay.hpp` (character state, velocity, impulses, sphere casts, overlaps); a `CharacterController` with `customMovement` takes a full 3D velocity per tick (no engine gravity or jump) and the resulting real velocity is read back.
Why: Source/Apex-style movement (air strafe, bunny hop, slide) needs the game to own the velocity; exposing Jolt types would break the dependency direction (decision 026).
Consequence: movement code runs in the fixed update (`sim.tick_rate`), so it is deterministic with `--fixed-dt`; with acceleration, friction and `customMovement` all 0 the old behaviour is bit-identical.
