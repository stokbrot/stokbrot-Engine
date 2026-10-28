# Learning game code from scratch: from a counter to a sliding door

This tutorial teaches how game code works in Stokbrot Engine. Every program is built in small steps and every line is explained.
You write five small components (a counter, a spinner, a bobber, a door, a button); each adds exactly one idea. At the end a
sliding door opens when you press **E** next to a button.

Needed: the editor started from the installed SDK (see [SDK.md](SDK.md)), Visual Studio's "Desktop development with C++" tools,
and a new project (**File > New Project**). Here the project is called `MyGame`. Basic C++
helps (what a `struct`, a `float` and an `if` are); each line is explained anyway.

Contents: [0 Big picture](#0-the-big-picture) / [1 Counter](#1-a-counter-your-first-component) /
[2 Spinner](#2-a-spinner-changing-the-world) / [3 Bobber](#3-a-bobber-reading-and-writing-the-position) /
[4 Door](#4-the-door-moving-toward-a-goal-and-listening) / [5 Button](#5-the-button-input-finding-sending) /
[6 What STOK_COMPONENT writes for you](#6-what-stok_component-writes-for-you) /
[7 When something goes wrong](#7-when-something-goes-wrong) / [8 Other engines](#8-how-other-engines-do-this)

---

## 0. The big picture

A game is a list of **things** in a world and a loop that changes them many times per second.

| Word | What it is | Example |
|---|---|---|
| **Entity** | A thing in the scene: an id and a name. | the door, the player, a lamp |
| **Component** | A `struct` you attach to an entity. Its **fields** are data you can edit in the Inspector; its **functions** are what that thing does. | `Door { open, speed, progress }` |
| **Hook** | A function with a fixed name that the engine calls for you. | `update(self, dt)` runs every tick |

You write a component like this and nothing else:

```cpp
#include "stok/game.hpp"

struct Spin {
    float degreesPerSecond = 90.0f;

    void update(game::Entity self, float dt) { self.rotateY(degreesPerSecond * dt); }
};
STOK_COMPONENT(Spin, degreesPerSecond)
```

The hooks (all optional, add the ones you need):

| Hook | When it runs | Typical use |
|---|---|---|
| `start(game::Entity self)` | once before the first tick of each instance, and again after the code was rebuilt | find other entities, set up timers |
| `earlyUpdate(game::Entity self, float dt)` | every tick, before physics | read input, set movement |
| `update(game::Entity self, float dt)` | every tick, after physics | most gameplay |
| `frame(game::Entity self, float dt)` | every drawn frame | visuals, camera, UI text |
| `event(game::Entity self, std::string_view name)` | a game event was sent to this entity | "door.open", damage |

A **tick** is one step of the simulation (60 per second by default). `dt` ("delta time") is the length of one tick in seconds,
about 0.0167. Movement formulas multiply by `dt` so things move the same speed on a slow and a fast computer: 2 meters per second
times 0.0167 seconds is 0.033 meters this tick.

`self` is the entity this component sits on. `game::Entity` is a small handle (cheap to copy) with methods such as
`self.position()`, `self.rotateY(degrees)`, `self.find("name")`; type `self.` in VS Code and the list shows everything.

Your code lives in `MyGame\code\src\`: every `.cpp` there becomes part of one DLL, the **game module**. **You do not build it by
hand**: the editor watches the folder, and a moment after you **save** a file it rebuilds and loads the new code into the running
editor. Errors appear in the Console (double-click one to jump to the line). You never edit CMake or `module.cpp`.

---

## 1. A counter: your first component

Goal: an entity that counts the seconds since Play started. It is the smallest complete program; every later step is this
program plus one idea.

1. In the editor: **Code > New Component...** Name `Counter`; **+ Field** `seconds`, type `float`; **Create**.

The editor writes `code\src\counter.cpp` and opens it. Make it look like this (the generated file differs only in comments):

```cpp
#include "stok/game.hpp"

struct Counter {
    float seconds = 0.0f;

    void update(game::Entity self, float dt) {
        (void)self;
        seconds += dt;
    }
};
STOK_COMPONENT(Counter, seconds)
```

### Line by line

```cpp
#include "stok/game.hpp"
```
One header gives you everything: `game::Entity`, `STOK_COMPONENT`, vectors and rotations (`glm::vec3`, `glm::quat`), `std::string`,
`std::clamp` and the math functions. `#include` pastes another file in, so the compiler knows those names.

```cpp
struct Counter {
```
A `struct` is a bundle of variables and functions. This one is the **component**.

```cpp
    float seconds = 0.0f;
```
A field: a decimal number, starting at 0. `0.0f` has an `f` because it is a `float` (not the larger `double`). Fields are the data
the Inspector shows and the scene file saves.

```cpp
    void update(game::Entity self, float dt) {
```
The hook. `void` means it returns nothing. The engine calls it once per tick for **every entity that has a Counter**, so
ten counters run ten times, each with its own `seconds`.

```cpp
        (void)self;
```
This counter does not use `self`. The project compiles with "warnings are errors", and an unused parameter is a warning; this line
uses it in a way that does nothing. (Or leave the name out: `void update(game::Entity, float dt)`.)

```cpp
        seconds += dt;
```
`+=` adds to the variable. After 60 ticks `seconds` is about 1.

```cpp
STOK_COMPONENT(Counter, seconds)
```
Tells the engine "this struct is a component; these are its editable fields". Without this line nothing happens. Every field you
want in the Inspector and in the scene file is listed here, by name. [Section 6](#6-what-stok_component-writes-for-you) shows what
it stands for.

### Build and look

1. **Save** the file. Watch the status bar: "Building code..." and then the module reloads. No Ctrl+B needed (Ctrl+B still builds
   on demand).
2. Select any entity (for example **Main Camera**), **Add Component > MyGame.Counter**.
3. **Play**. The Inspector shows `seconds` going up. Stop: it resets, because Play works on a copy of the scene.

---

## 2. A spinner: changing the world

New idea: **doing something to the entity** with `self`.

```cpp
#include "stok/game.hpp"

struct Spin {
    float degreesPerSecond = 90.0f;

    void update(game::Entity self, float dt) { self.rotateY(degreesPerSecond * dt); }
};
STOK_COMPONENT(Spin, degreesPerSecond)
```

Make it with **Code > New Component... > Spin** and replace the generated file with this. `self.rotateY(degrees)` turns the entity around its own vertical axis. The amount
is `degreesPerSecond * dt`: speed times time is distance, the same idea as the meters above. Add a cube
(**Entity > Add > Cube**), **Add Component > MyGame.Spin**, Play: it turns once in 4 seconds. Change `degreesPerSecond` in the
Inspector while playing.

Other things `self` can do: `setPosition`, `move`, `rotate(axis, degrees)`, `lookAt(point)`, `setScale`, `forward()`, `destroy()`.
Rotation is **local** (relative to the parent), Y is up, a unit is a meter.

---

## 3. A bobber: reading and writing the position

New idea: **read, change, write back**. You cannot change one coordinate of a position in place; you read the whole position, change
what you need and set it again.

```cpp
#include "stok/game.hpp"

struct Bobber {
    float height = 0.5f;
    float speed = 1.0f;
    float baseY = 1.0f;
    float time = 0.0f;

    void update(game::Entity self, float dt) {
        time += dt;
        glm::vec3 p = self.position();
        p.y = baseY + height * std::sin(time * speed * 6.2831853f);
        self.setPosition(p);
    }
};
STOK_COMPONENT(Bobber, height, speed, baseY, time)
```

```cpp
time += dt;
```
A clock that belongs to this component.

```cpp
glm::vec3 p = self.position();
```
A `glm::vec3` is three floats: `p.x`, `p.y`, `p.z`. This copies the entity's position into a local variable `p`.

```cpp
p.y = baseY + height * std::sin(time * speed * 6.2831853f);
```
`std::sin` goes smoothly between -1 and 1 and repeats every 2 pi (6.2831853) of its input. `time * speed * 2 pi` makes it repeat
`speed` times per second. Times `height` it swings that many meters up and down around `baseY`. `baseY` must equal the cube's own `y`,
or it jumps on the first tick.

```cpp
self.setPosition(p);
```
Writes the changed copy back. Without this line the change would be thrown away at the closing brace.

Try: put it on a cube at `y = 1`, Play, and edit `speed` while it runs.

---

## 4. The door: moving toward a goal, and listening

New ideas: a **goal** that changes (`open`), moving **toward** it at a limited speed, and the `event` hook.

```cpp
#include "stok/game.hpp"

struct Door {
    bool open = false;
    float closedY = 1.5f;
    float openHeight = 3.0f;
    float speed = 2.0f;
    float progress = 0.0f;

    void update(game::Entity self, float dt) {
        const float target = open ? openHeight : 0.0f;
        const float step = speed * dt;
        progress += std::clamp(target - progress, -step, step);

        glm::vec3 p = self.position();
        p.y = closedY + progress;
        self.setPosition(p);
    }

    void event(game::Entity self, std::string_view name) {
        (void)self;
        if (name == "door.open") {
            open = true;
        }
    }
};
STOK_COMPONENT(Door, open, closedY, openHeight, speed, progress)
```

```cpp
const float target = open ? openHeight : 0.0f;
```
The goal as a number: how far open the door should be right now. `a ? b : c` means "if `a` then `b` else `c`".

```cpp
const float step = speed * dt;
```
The most the door may move this tick (at 2 m/s about 0.033 m).

```cpp
progress += std::clamp(target - progress, -step, step);
```
The heart of it. `target - progress` is how far the door still has to go (positive: rise, negative: fall, zero: there).
`std::clamp(value, low, high)` limits a value to a range, here `-step` to `+step`. So each tick the door moves the whole remaining
distance, but never more than one step. Far away: full steps (constant speed). Almost there: the last bit exactly, so it
lands on the goal and never shakes around it. It also works backwards: untick `open` and the door comes down from where it is.

```cpp
p.y = closedY + progress;
```
The Bobber's read-modify-write again: closed height plus progress. `closedY` must equal the door's own `y`.

```cpp
void event(game::Entity self, std::string_view name) {
    if (name == "door.open") { open = true; }
}
```
The `event` hook runs when somebody sends a **game event** with this entity as the target (the Button does that in the next step). `name`
is the message text. `std::string_view` is a read-only view of text; `==` compares it with a quoted text. The door knows nothing
about buttons; it only knows the message `door.open`.

### Make the room

1. **Entity > Add > Cube**, name `door`, position `0, 1.5, -3`, scale `2, 3, 0.4`. Add **Collider** and **RigidBody** with
   `kind` **Kinematic** (moved by your code; physics pushes other things out of its way but never moves it).
2. Two cubes `wall_left` (`-3.5, 1.5, -3`, scale `5, 3, 0.4`) and `wall_right` (`3.5, 1.5, -3`) as the frame, and a plane as floor.
3. **Add Component > MyGame.Door** to `door`; the defaults fit (`closedY` 1.5 is the door's `y`).
4. Save the code, Play, tick **open** in the Inspector: the door slides up 3 meters in 1.5 seconds. Untick: it slides back.

---

## 5. The button: input, finding, sending

New ideas: **input actions**, **finding** another entity by name, and **sending an event**.

```cpp
#include "stok/game.hpp"

struct Button {
    float radius = 4.0f;
    std::string who = "Main Camera";
    std::string message = "door.open";
    std::string target = "door";
    bool once = true;
    int presses = 0;

    void update(game::Entity self, float dt) {
        (void)dt;
        if (!self.pressed("Interact")) {
            return;
        }
        const game::Entity player = self.find(who);
        if (!player.valid()) {
            return;
        }
        if (self.distanceTo(player) > radius || (once && presses > 0)) {
            return;
        }
        ++presses;
        self.send(message, self.find(target));
    }
};
STOK_COMPONENT(Button, radius, who, message, target, once, presses)
```

```cpp
std::string who = "Main Camera";
std::string message = "door.open";
std::string target = "door";
```
Text fields. Because they are data you choose in the Inspector *who* must be near, *which message* is sent and *to whom*. The same
component can open a door, start an alarm or switch on a light.

```cpp
if (!self.pressed("Interact")) { return; }
```
`pressed` is true in the one tick in which the key goes **down** (`down` is true while held, `released` when it comes up).
`"Interact"` is an **action** of the project's input settings (**File > Project Settings > Input**, bound to **E** in every new project).
Code asks for the action, never for the key, so keys can be rebound without touching code. `return` leaves the function for this
tick, so on the ticks where nobody pressed anything the button costs almost nothing.

```cpp
const game::Entity player = self.find(who);
if (!player.valid()) { return; }
```
`find` looks for the entity with that **Name** (as shown in the hierarchy) and gives a handle. `valid()` is false if there is none
(a typo in the name: the button silently does nothing, see the table below). In your own game with a character, `who` would be
`player`; here it is the camera, which stands still at `0, 2, 6` while you Play.

```cpp
if (self.distanceTo(player) > radius || (once && presses > 0)) { return; }
```
Two reasons to do nothing: too far away, **or** (`||`) a one-time button that was used already. Writing the skip conditions first
keeps the real work flat at the end.

```cpp
++presses;
self.send(message, self.find(target));
```
Counts the press, then sends the message to the entity called `door`. In section 4 that arrives in the Door's `event` hook.
`self.emit("name")` instead sends an event with *this* entity as the target.

### Place it and play

1. **Entity > Add > Cube**: name `button`, position `0, 1, 3`, scale `0.3, 0.3, 0.1` (the camera is 3 m away; `radius` is 4).
2. **Add Component > MyGame.Button**. Check `target` says `door` (exact name, case counts).
3. Save, **Play**, press **E**. The door slides up.

Try: a second door `door2` and a second button whose `target` is `door2`. Both work independently with no code change. That is
the payoff of data in components.

---

## 6. What STOK_COMPONENT writes for you

There is no magic and no hidden cost. For the Spin of section 2 the macro stands for what you would write by hand:

```cpp
void registerTypes(stok::TypeRegistry &types) {
    types.registerComponent<Spin>("MyGame.Spin").field("degreesPerSecond", &Spin::degreesPerSecond);
}

void registerSystems(stok::SystemRegistrar &systems) {
    systems.add(stok::Stage::PostSimulation, "Spin.update", [](stok::World &world, const stok::StageContext &context) {
        const float dt = static_cast<float>(context.dt);
        for (auto [entity, spin] : world.registry().view<Spin>().each()) {
            spin.update(game::Entity(world, entity), dt);
        }
    });
}

stok::ModulePart part{registerTypes, registerSystems};
```

* The component is registered under `ProjectName.Struct` (the name in **Add Component** and in `.scene` files) with the fields you listed.
* **One system per hook that exists**, nothing for a hook you did not write. Each is a plain loop over all entities that have the
  component, with the hook inlined: no virtual calls, no per-entity `std::function`. It measures within noise of the hand-written loop
  (decision 117).
* You can still write systems yourself (`stok::SystemRegistrar::add`, see [SDK.md](SDK.md) and `projects/fps_game`) for logic that spans
  entities, such as a score board; or put such logic on one "manager" entity as a component. Both styles live in one module.
* Tooltips and ranges for the Inspector: add `static void describe(game::Describe<Door> &d) { d.on("speed").tooltip("Meters per second").range(0, 10); }`
  to the struct.

---

## 7. When something goes wrong

| What you see | Why, and the fix |
|---|---|
| The Console shows a red line like `door.cpp(42): error C2065: 'foo': undeclared identifier` | **Double-click** it: the file opens at that line. The text after `error` says what is wrong: usually a typo, a missing `;`, or a field not declared. Fix and save; it rebuilds on its own. |
| `unreferenced parameter` / `C4100` | A parameter is never used. Use `(void)name;` or leave out its name: `void update(game::Entity, float dt)`. (Warnings are errors on purpose.) |
| `conversion from 'double' to 'float'` | Add `static_cast<float>(...)` or write the number as `1.5f`. |
| Nothing changed after saving | Look at the status bar and Console: the build failed, or build on save is off (cvar `editor.code.auto_build`). Ctrl+B builds on demand. |
| The component is missing in **Add Component** | The build did not finish, or the struct has no `STOK_COMPONENT(...)` line. |
| A field is missing in the Inspector | It is not listed in `STOK_COMPONENT(...)`. |
| Ctrl+B says the editor is not an installed SDK | You started the editor from the engine's build folder. Start it from the SDK's `bin` folder. |
| Play: the button does nothing | In order: (1) is there an entity named exactly like `who` (`Main Camera`)? (2) does `target` equal the door's name? (3) is the distance under `radius`? (4) does Project Settings > Input contain `Interact`? (5) `presses` already 1 and `once` ticked? |
| The door looks stuck inside the wall | `closedY` does not match its `position.y`. |

When unsure which line runs, watch the values in the Inspector during Play (like `seconds` and `progress`).

---

## 8. How other engines do this

The same problem ("run my rule for every door, every frame") in other engines:

| | Where your logic lives | How the door looks |
|---|---|---|
| **Unity** | A `MonoBehaviour` class on a GameObject with `Update()`, `Start()`. | `class Door : MonoBehaviour { public bool open; void Update() { ... } }` |
| **Unreal** | An `Actor` or component with `Tick(DeltaTime)`, or a Blueprint. | `ADoor::Tick(float DeltaTime)` |
| **Godot** | A script on a node: `_process(delta)`, **signals** for messages. | `func _process(delta): ...` |
| **Stokbrot** | A component struct with hooks: `update(self, dt)`, `event(self, name)`. | what you just wrote |

It is nearly one-to-one with Unity: a component with fields (public fields = Inspector), `Update` = `update`, `Start` = `start`,
`GetComponent` = `self.get<T>()`, `Find` = `self.find`, `SendMessage` = `self.send`, `Input.GetButtonDown` = `self.pressed`.

What differs:

* **Components are plain data in compact lists.** The engine loops over all doors at once instead of calling a method on each
  object, which is faster for many identical things (bullets, pickups, enemies), and the editor and the scene files can show and save
  any component because the fields are named in `STOK_COMPONENT`.
* **Hot reload keeps the values.** A rebuild swaps the code and keeps the data (`progress` survives a save), because the data is
  separate from the code. After a reload `start` runs again for every instance, so timers you set up there are set up again.
* **It is C++**: no garbage collector, no script sandbox, full speed, and the compiler is stricter than C#'s.

Under the hood it is an ECS (entity component system, here the EnTT library); the hooks are the friendly front of it.

---

## Where to go next

* `self.after(2.0, [..]{ ... })` runs a function in 2 seconds, `self.every(...)` repeats it. Use it in `start` to close the door
  again after a delay.
* `self.playSound("name")` for a door sound; `self.raycast(direction, distance)` to see what is in front.
* Ease the door in and out: use a smoothstep of `progress / openHeight` for the position.
* The `frame` hook is for things drawn every frame (a camera that follows, a text prompt); `earlyUpdate` for reading input before physics.
* Everything else in the game API (UI, save games, navigation, spawning) is `game::...(self.world(), ...)` from `stok/game/gameplay.hpp`.
