# 050 Contact events are Begin/End per body pair, collected during step() and polled afterwards

- Triggers are Jolt sensors (`PhysicsBodyDesc::sensor`, Static or Kinematic only). A ContactListener counts touching sub-shape pairs per body pair and emits one Begin (0 to 1) and one End (1 to 0); no per-frame "stay" events, ask `touching(id)` instead.
- The listener runs inside Update (possibly on job threads), so it only appends to a mutex-guarded list; step() sorts it by (a, b, kind) and the game reads `contactEvents()` after the step. Never call back into the world from a listener.
- Solid contacts are opt-in per body (`contactEvents`) to avoid event floods; sensors always report. Jolt ends contacts of sleeping bodies, so a resting body with `contactEvents` reports End when it sleeps and Begin when woken (documented, not hidden).
