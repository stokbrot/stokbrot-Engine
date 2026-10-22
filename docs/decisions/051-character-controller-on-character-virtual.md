# 051 The character controller is Jolt CharacterVirtual behind PhysicsWorld, driven by a velocity input

- `createCharacter` / `updateCharacter(id, {velocity, jump, crouch}, dt)`: the game supplies the wanted horizontal velocity, the controller adds gravity, ground velocity and jumps, and calls ExtendedUpdate (slide, walk stairs up to stepHeight, stick to floor). Nothing else moves it; the update is separate from `step()` and may come before or after it.
- Jump speed is `sqrt(2 g h) + g dt / 2` because gravity is applied in the same update; the apex then equals `jumpHeight` (tested within 2 percent). Air control is full (the input velocity replaces the horizontal velocity every tick); inertia or acceleration belongs in the game layer.
- Crouch swaps between two capsule shapes with SetShape; standing up is refused (stays crouched) while the head would penetrate geometry. The character owns an inner kinematic body so sensors, raycasts and contact events see it; destroyBody refuses it.
- Feel (acceleration, coyote time, jump buffering, camera) is deliberately not here: that is the Phase 7 human tuning check with real input.
