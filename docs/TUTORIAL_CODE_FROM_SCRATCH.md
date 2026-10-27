# Learning game code from scratch: from a counter to a sliding door

This tutorial teaches how game code works in Stokbrot Engine. It does **not** ask you to paste code you do not understand:
every program is built in small steps, and every line is explained right after it. You will write five small programs
(a counter, a spinner, a bobber, a door, a button) and each one adds exactly one new idea. At the end you have the sliding
door that opens when you press **E**.

Needed: the editor started from the installed SDK (see [TUTORIAL_DOOR_FULL.md](TUTORIAL_DOOR_FULL.md) Part A if you do not
have one yet), Visual Studio's "Desktop development with C++" tools, and a project made from the **Game Code** template. In this
tutorial the project is called `MyGame`. Basic C++ helps (what a `struct`, a `float` and a `for` loop are), but each line is
explained anyway.

Contents: [0 The big picture](#0-the-big-picture) / [1 Counter](#1-a-counter-your-first-component-and-system) /
[2 Spinner](#2-a-spinner-changing-the-world) / [3 Bobber](#3-a-bobber-reading-and-writing-the-position) /
[4 Door](#4-the-door-moving-toward-a-goal) / [5 Button](#5-the-button-talking-through-events) /
[6 When something goes wrong](#6-when-something-goes-wrong) / [7 Other engines](#7-how-other-engines-do-this)

---

## 0. The big picture

A game is a list of **things** in a world, and a loop that changes them many times per second. This engine splits that into
three words. Learn them first; everything else is detail.

| Word | What it is | Example |
|---|---|---|
| **Entity** | A thing in the scene. By itself it is only an id and a name. | the door, the player, a lamp |
| **Component** | A bundle of **data** that you attach to an entity. It has no behavior. | `Door { open, speed, progress }` |
| **System** | A **function** that runs every tick and works on every entity that has a certain component. | "move every Door toward its goal" |

The rule of thumb: *components say what a thing is, systems say what happens.* The editor shows components in the Inspector
(you can edit their values without touching code); your systems do the work. Code is divided the same way in a file: a `struct`
(the component), a function that **registers** it (so the editor and the scene files know it exists), and a function that
adds the **system**.

A **tick** is one step of the simulation (60 per second by default). A system runs once per tick. `dt` ("delta time") is the length of one
tick in seconds, about 0.0167. Almost every movement formula multiplies by `dt`, so that things move the same speed on a slow
or a fast computer: "2 meters per second" times 0.0167 seconds is 0.033 meters this tick.

Your code lives in `MyGame\code\src\`. Each `.cpp` file there becomes part of one DLL, the **game module**. The editor builds it
(**Code > Build Code**, **Ctrl+B**) and loads it again without restarting. You never edit CMake or `module.cpp`.

---

## 1. A counter: your first component and system

Goal: an entity that counts the seconds since Play started. Not exciting, but it is the smallest complete program, and every
later step is this program plus one idea.

### 1.1 Create the file

1. In the editor: **Code > New Component...**
2. Name: `Counter`. Click **+ Field**, call it `seconds`, type `float`. **Create**.

The editor writes `code\src\counter.cpp` and opens it. It contains the same skeleton you see below (plus a comment saying
`your code here`). Replace the whole file with this, and read on; the explanation follows:

```cpp
#include "stok/game/module_parts.hpp"
#include "stok/scene/reflection.hpp"
#include "stok/scene/world.hpp"

namespace {

struct Counter {
    float seconds = 0.0f;
};

void registerTypes(stok::TypeRegistry &types) {
    types.registerComponent<Counter>("MyGame.Counter")
        .field("seconds", &Counter::seconds)
        .tooltip("Seconds since Play started");
}

void registerSystems(stok::SystemRegistrar &systems) {
    systems.add(stok::Stage::PostSimulation, "counter", [](stok::World &world, const stok::StageContext &context) {
        for (const stok::Entity entity : world.registry().view<Counter>()) {
            Counter &counter = world.registry().get<Counter>(entity);
            counter.seconds += static_cast<float>(context.dt);
        }
    });
}

stok::ModulePart part{registerTypes, registerSystems};

} // namespace
```

### 1.2 Reading it, line by line

```cpp
#include "stok/game/module_parts.hpp"
```
Pulls in `stok::ModulePart`, the thing that lets this file join the game module (last lines of the file).

```cpp
#include "stok/scene/reflection.hpp"
```
"Reflection" is how the engine learns the *names* of your struct and its fields at runtime. Without it the Inspector could not
show a field called `seconds`. This header provides `TypeRegistry` and `registerComponent`.

```cpp
#include "stok/scene/world.hpp"
```
The world: it holds all entities and components. Needed for `World` and `world.registry()`.

```cpp
namespace {
...
} // namespace
```
An anonymous namespace. Everything inside is private to this file, so two files can both have a function called
`registerTypes` without clashing. (All generated files do this.)

```cpp
struct Counter {
    float seconds = 0.0f;
};
```
**This is the component.** A plain struct, only data. `= 0.0f` is the starting value when you add the component to an entity.
`f` makes it a `float` (32 bit decimal number), not a `double`.

```cpp
void registerTypes(stok::TypeRegistry &types) {
    types.registerComponent<Counter>("MyGame.Counter")
```
The engine calls this function once when the module loads. `registerComponent<Counter>` says: "there is a component type
`Counter`, and its name in the editor and in scene files is `MyGame.Counter`". The prefix (the project name) stops different
projects from fighting over a name like `Door`. The editor generator writes it for you.

```cpp
        .field("seconds", &Counter::seconds)
        .tooltip("Seconds since Play started");
```
Each `.field(name, pointer)` publishes one member. `&Counter::seconds` means "the member `seconds` of `Counter`": it is how the
engine finds where in memory the number lives, for any `Counter`. The calls chain (each returns the registration so you can
keep going). `.tooltip` is the text when hovering the field. Fields you do not register are invisible to the editor and are not
saved in scenes. The `;` ends the whole chain.

```cpp
void registerSystems(stok::SystemRegistrar &systems) {
    systems.add(stok::Stage::PostSimulation, "counter", [](stok::World &world, const stok::StageContext &context) {
```
Another function the engine calls once. `systems.add(stage, name, function)` adds a system:

* `stok::Stage::PostSimulation`: **when** in the tick it runs. A tick has stages in a fixed order; "post simulation" is after
  physics, which is where game logic usually goes. (`PreSimulation` is before physics. We use it once, in step 5.)
* `"counter"`: a name, used in logs and the profiler.
* `[](...) { ... }`: a **lambda**: a small unnamed function written in place. The `[]` is its capture list (empty: it needs
  nothing from outside), `(stok::World &world, const stok::StageContext &context)` its parameters. The engine hands in the
  world and the context of this tick. `&` means "give me the real world, not a copy".

```cpp
        for (const stok::Entity entity : world.registry().view<Counter>()) {
```
`world.registry()` is the container of all components (it is an EnTT registry). `view<Counter>()` is "every entity that has a
`Counter`". The loop runs once for each such entity, so with no `Counter` anywhere, the system costs nothing. `entity` is just
an id.

```cpp
            Counter &counter = world.registry().get<Counter>(entity);
```
Fetches the actual component of that entity. The `&` is important: `counter` is a **reference**, another name for the real data,
so changes to it change the real component. Without `&` you would modify a copy that is thrown away.

```cpp
            counter.seconds += static_cast<float>(context.dt);
```
Adds this tick's length to the total. `context.dt` is a `double`, so `static_cast<float>` converts it to match (the compiler
at warning level 4 refuses to do that silently).

```cpp
stok::ModulePart part{registerTypes, registerSystems};
```
A global object whose only job is to **introduce** this file to the module: "when you load, call these two functions".
This is why you never edit a central list when you add a file.

### 1.3 Build and look

1. **Code > Build Code** (Ctrl+B). The first build takes a minute; the status bar says *Build finished*.
2. Select any entity (make a cube first if the scene is empty: **Entity > Add > Cube**). **Add Component > MyGame.Counter**.
3. Press **Play** and watch `seconds` in the Inspector climb. Stop: the scene goes back to how it was before Play.

You have just made data (`Counter`), told the engine about it (`registerTypes`), and made something happen to it every tick
(`registerSystems`). The rest of the tutorial changes only *what the system does*.

---

## 2. A spinner: changing the world

New idea: a system can change the entity's **transform** (position and rotation), so things move on screen.

Create a new component `Spinner` with fields `degreesPerSecond` and `angle` (both float), then replace the file with:

```cpp
#include "stok/game/gameplay.hpp"
#include "stok/game/module_parts.hpp"
#include "stok/scene/reflection.hpp"
#include "stok/scene/world.hpp"

#include <glm/gtc/quaternion.hpp>

namespace {

namespace game = stok::game;

struct Spinner {
    float degreesPerSecond = 90.0f;
    float angle = 0.0f;
};

void registerTypes(stok::TypeRegistry &types) {
    types.registerComponent<Spinner>("MyGame.Spinner")
        .field("degreesPerSecond", &Spinner::degreesPerSecond)
        .tooltip("How fast it turns")
        .range(-720.0, 720.0)
        .field("angle", &Spinner::angle)
        .tooltip("Current angle in degrees (filled in by the game)");
}

void registerSystems(stok::SystemRegistrar &systems) {
    systems.add(stok::Stage::PostSimulation, "spinner", [](stok::World &world, const stok::StageContext &context) {
        for (const stok::Entity entity : world.registry().view<Spinner>()) {
            Spinner &spinner = world.registry().get<Spinner>(entity);
            spinner.angle += spinner.degreesPerSecond * static_cast<float>(context.dt);

            const game::EntityId id = static_cast<game::EntityId>(entity);
            const glm::quat turn = glm::angleAxis(glm::radians(spinner.angle), glm::vec3(0.0f, 1.0f, 0.0f));
            game::setRotation(world, id, turn);
        }
    });
}

stok::ModulePart part{registerTypes, registerSystems};

} // namespace
```

### What is new

```cpp
#include "stok/game/gameplay.hpp"
namespace game = stok::game;
```
`gameplay.hpp` is the **gameplay façade**: a set of simple functions for the things game code does all the time (move things,
find things, play sounds, send events, read input). The second line is a shorthand: you may now write `game::setRotation`
instead of `stok::game::setRotation`. It sits inside the anonymous namespace so it stays private to this file.

```cpp
#include <glm/gtc/quaternion.hpp>
```
GLM is the maths library (vectors, matrices, quaternions). A **quaternion** (`glm::quat`) is how rotations are stored: it
avoids the problems of storing three angles. You almost never look inside one; you create it with a helper.

```cpp
.range(-720.0, 720.0)
```
Limits the field in the Inspector (a slider between those numbers). It goes *after* the `.field` it belongs to, like
`.tooltip`.

```cpp
spinner.angle += spinner.degreesPerSecond * static_cast<float>(context.dt);
```
The key formula of game code: **speed times dt**. 90 degrees per second times 0.0167 seconds = 1.5 degrees this tick. After
one second the 60 ticks add up to 90 degrees. The Spinner stores the sum in `angle`.

```cpp
const game::EntityId id = static_cast<game::EntityId>(entity);
```
The façade identifies entities by `EntityId` (a plain integer), while the registry uses `stok::Entity`. They are the same
number in two types; `static_cast` converts. You write exactly this line in every system that uses the façade.

```cpp
const glm::quat turn = glm::angleAxis(glm::radians(spinner.angle), glm::vec3(0.0f, 1.0f, 0.0f));
```
Builds a rotation: "turn by this angle around this axis". Three things are going on:

* `glm::radians(x)` converts degrees to radians; GLM wants radians.
* `glm::vec3(0, 1, 0)` is the axis: Y is **up** in this engine, so turning around Y is turning like a record player.
* `angleAxis(angle, axis)` returns the quaternion. `const` because we never change it afterwards.

```cpp
game::setRotation(world, id, turn);
```
Writes that rotation onto the entity. Why not write `transform.rotation = ...` directly? The façade also keeps the derived
data (the world matrix, physics bodies) in step. Rule: **change positions and rotations through the façade.**

**Build and try:** Ctrl+B, add `MyGame.Spinner` to a cube, Play. The cube turns. Change `degreesPerSecond` to -300 while it
runs: values you change in the Inspector during Play take effect immediately, because the system reads them every tick.

---

## 3. A bobber: reading and writing the position

New idea: **read** a value from the entity, change part of it, write it back.

Create `Bobber` (float fields `centerY`, `height`, `speed`, `time`). The file is the Spinner's skeleton again; only the struct and
the loop differ:

```cpp
#include "stok/game/gameplay.hpp"
#include "stok/game/module_parts.hpp"
#include "stok/scene/reflection.hpp"
#include "stok/scene/world.hpp"

#include <cmath>

namespace {

namespace game = stok::game;

struct Bobber {
    float centerY = 1.0f;
    float height = 0.5f;
    float speed = 2.0f;
    float time = 0.0f;
};

void registerTypes(stok::TypeRegistry &types) {
    types.registerComponent<Bobber>("MyGame.Bobber")
        .field("centerY", &Bobber::centerY)
        .tooltip("Height it floats around; set it to the entity's position.y")
        .field("height", &Bobber::height)
        .tooltip("How far up and down it moves")
        .field("speed", &Bobber::speed)
        .tooltip("Bobs per 2*pi seconds")
        .field("time", &Bobber::time)
        .tooltip("Running clock (filled in by the game)");
}

void registerSystems(stok::SystemRegistrar &systems) {
    systems.add(stok::Stage::PostSimulation, "bobber", [](stok::World &world, const stok::StageContext &context) {
        for (const stok::Entity entity : world.registry().view<Bobber>()) {
            Bobber &bobber = world.registry().get<Bobber>(entity);
            bobber.time += static_cast<float>(context.dt);

            const game::EntityId id = static_cast<game::EntityId>(entity);
            glm::vec3 p = game::position(world, id);
            p.y = bobber.centerY + bobber.height * std::sin(bobber.time * bobber.speed);
            game::setPosition(world, id, p);
        }
    });
}

stok::ModulePart part{registerTypes, registerSystems};

} // namespace
```

### What is new

```cpp
glm::vec3 p = game::position(world, id);
```
`glm::vec3` is a 3D vector `(x, y, z)`: here the position in meters (Y is up). `game::position` **returns a copy**. Changing
`p` changes nothing in the world yet.

```cpp
p.y = bobber.centerY + bobber.height * std::sin(bobber.time * bobber.speed);
```
Only the height is set; `x` and `z` stay as they were, so you can still place the object anywhere sideways. `std::sin` is the
sine wave: it swings between -1 and +1 as its input grows. Multiplied by `height` it swings between -0.5 and +0.5 meters;
adding `centerY` moves the whole swing up to where the object should float. `time * speed` controls how fast the wave runs.
`time` is its own running clock (like the Counter in step 1), kept in the component so it survives a code reload.

```cpp
game::setPosition(world, id, p);
```
**Writes the copy back.** This is the pattern you will see everywhere: *read, modify, write*. Forget the last line and nothing
moves.

`centerY` must be set by hand to the entity's own `position.y`, because the system overwrites `y` every tick (an object with
`position.y = 3` and `centerY = 1` jumps to 1 on the first tick). Door does the same with `closedY`. It is a known simplification:
a later version could remember the starting height by itself.

**Build and try:** put it on a sphere at `y = 1`; Play; it floats. Set `height` to 2 and `speed` to 6 for a nervous bounce.

---

## 4. The door: moving toward a goal

New ideas: a **goal** that changes (`open`), moving **toward** it at a limited speed, and why you must never overshoot.

This is the first file with a real game rule. Create the component `Door` with fields `open` (bool), `closedY`, `openHeight`,
`speed`, `progress` (float), and write it like this. The part for **events** at the top of `registerSystems` is step 5; for now
leave it out (it is marked) and add it later:

```cpp
#include "stok/game/gameplay.hpp"
#include "stok/game/module_parts.hpp"
#include "stok/scene/reflection.hpp"
#include "stok/scene/world.hpp"

#include <algorithm>
#include <cstdint>

namespace {

namespace game = stok::game;

struct Door {
    bool open = false;
    float closedY = 1.5f;
    float openHeight = 3.0f;
    float speed = 2.0f;
    float progress = 0.0f;
};

void registerTypes(stok::TypeRegistry &types) {
    types.registerComponent<Door>("MyGame.Door")
        .field("open", &Door::open)
        .tooltip("Tick to open the door")
        .field("closedY", &Door::closedY)
        .tooltip("Height of the door while closed; set it to the entity's position.y")
        .field("openHeight", &Door::openHeight)
        .tooltip("How far it slides up (meters)")
        .field("speed", &Door::speed)
        .tooltip("Meters per second")
        .field("progress", &Door::progress)
        .tooltip("How far it is open right now (filled in by the game)");
}

void registerSystems(stok::SystemRegistrar &systems) {
    // Part 1 (step 5): listen for "door.open" events. Handlers belong to the running code, so register them again after every reload.
    systems.add(stok::Stage::PreSimulation, "door_handlers", [](stok::World &world, const stok::StageContext &) {
        static uint32_t seen = UINT32_MAX;
        if (game::callbacksStale(world, seen)) {
            game::onEvent(world, "door.open", [&world](game::EntityId subject) {
                if (!game::alive(world, subject)) {
                    return;
                }
                if (Door *door = world.registry().try_get<Door>(static_cast<stok::Entity>(subject))) {
                    door->open = true;
                }
            });
        }
    });

    // Part 2: move every door toward where it should be.
    systems.add(stok::Stage::PostSimulation, "doors", [](stok::World &world, const stok::StageContext &context) {
        for (const stok::Entity entity : world.registry().view<Door>()) {
            Door &door = world.registry().get<Door>(entity);

            const float target = door.open ? door.openHeight : 0.0f;
            const float step = door.speed * static_cast<float>(context.dt);
            door.progress += std::clamp(target - door.progress, -step, step);

            const game::EntityId id = static_cast<game::EntityId>(entity);
            glm::vec3 p = game::position(world, id);
            p.y = door.closedY + door.progress;
            game::setPosition(world, id, p);
        }
    });
}

stok::ModulePart part{registerTypes, registerSystems};

} // namespace
```

Only Part 2 matters in this step. Reading its middle:

```cpp
const float target = door.open ? door.openHeight : 0.0f;
```
The **goal**, as a number: how far open the door should be *right now*. `a ? b : c` is "if `a` then `b` else `c`". Open
means 3 meters up, closed means 0.

```cpp
const float step = door.speed * static_cast<float>(context.dt);
```
The most the door may move in this tick: speed times dt, as in the Spinner. At 2 m/s that is about 0.033 m.

```cpp
door.progress += std::clamp(target - door.progress, -step, step);
```
The heart of it. `target - door.progress` is how far the door still has to go (positive: it must rise, negative: it must
fall, zero: it is there). `std::clamp(value, low, high)` limits a value to a range, here to between `-step` and `+step`.
So each tick the door moves **the whole remaining distance, but never more than one step**. Far away: it takes full steps
(constant speed). Almost there: the remaining distance is smaller than a step and the door lands exactly on the goal.

Why not simply `progress += step`? It would overshoot: at 2.99 meters the next step lands at 3.02, then you must correct, and
the door would shake around its goal. Clamping makes overshoot impossible. It also works backwards: untick `open` while it is
half open and `target - progress` is negative, so the door comes down again from where it is.

```cpp
p.y = door.closedY + door.progress;
```
Read-modify-write like the Bobber: the closed height plus the progress. That is why `closedY` must equal the door's `y`.

### Make the room

1. **Entity > Add > Cube**: name it `door`, position `0, 1.5, -3`, scale `2, 3, 0.4`. Add **Collider**, and **RigidBody**
   with `kind` **Kinematic** (a kinematic body is moved by your code; physics moves the player *out of its way* but never
   moves the door itself).
2. Two cubes `wall_left` (`-3.5, 1.5, -3`, scale `5, 3, 0.4`) and `wall_right` (`3.5, 1.5, -3`) with colliders make the frame, and
   a plane for the floor.
3. Add **MyGame.Door** to `door`. Defaults fit: `closedY` 1.5 is the door's own `y`.
4. Build (Ctrl+B), Play, and **tick `open` in the Inspector**. The door slides up 3 meters in 1.5 seconds. Untick it: it slides
   back.

Without the player you cannot walk through yet. The player entity (character, camera) is built in
[TUTORIAL_DOOR_FULL.md](TUTORIAL_DOOR_FULL.md) Part C; do that now if you want to walk, then come back. For this tutorial the
important thing is that the entity is named exactly `player`.

---

## 5. The button: talking through events

New ideas: **input**, **finding** other entities by name, and **events** so that two systems do not need to know each other.

The door should not be opened by ticking a box. A `Button` component decides *when*, and the door only has to *listen*. The
engine's way to connect them is an **event**: a message with a name (`"door.open"`) and an optional subject entity.
`emit(world, name, entity)` sends it; `onEvent(world, name, function)` registers a function that is called for it. The button
and the door share only the *text* `door.open`, so you can change or replace either one.

### 5.1 The listening side (already in `door.cpp`)

You have already put this at the top of `registerSystems`. Now it can be explained:

```cpp
systems.add(stok::Stage::PreSimulation, "door_handlers", [](stok::World &world, const stok::StageContext &) {
```
A second system, this one in `PreSimulation` (before physics and before the `doors` system, so the order is: handlers
register, buttons emit, doors move). Its parameter list leaves `context` without a name: we do not use `dt` here, and an
unnamed parameter avoids the "unused parameter" warning that this project treats as an error.

```cpp
static uint32_t seen = UINT32_MAX;
if (game::callbacksStale(world, seen)) {
```
Event handlers are **code**, and when you press Ctrl+B the old code is thrown away and the new loaded. So after every reload
the handlers must be registered again. `callbacksStale` answers "has this happened since I last looked?": true the first time
(the number `seen` starts at "never", `UINT32_MAX`) and true again after each reload. `static` makes `seen` live as long as the
program instead of one call. Without this check you would add the handler again every tick (60 duplicates per second).

```cpp
game::onEvent(world, "door.open", [&world](game::EntityId subject) {
```
"When someone emits `door.open`, call this lambda with the event's subject." `[&world]` is a **capture**: the lambda keeps a
reference to `world` so that it can use it later, when it is called (unlike our system lambdas, which get `world` as a parameter).

```cpp
if (!game::alive(world, subject)) { return; }
```
The subject might have been destroyed in the meantime, or never given (`NO_ENTITY`). Always check before using it.

```cpp
if (Door *door = world.registry().try_get<Door>(static_cast<stok::Entity>(subject))) {
    door->open = true;
}
```
`try_get<Door>` returns a **pointer** to the entity's `Door`, or null if it has none. The `if (Door *door = ...)` both declares
the pointer and tests it, so the body runs only for entities that really are doors. `->` is "member of the thing the pointer
points to". The handler only flips `open`; the `doors` system does the movement. That separation is on purpose: the handler
decides *what should be*, the system turns it into motion.

### 5.2 The sending side: a new component

Create `Button` (**Code > New Component**; fields `radius` float, `event` string, `target` string, `once` bool, `presses` int)
and fill it:

```cpp
#include "stok/game/gameplay.hpp"
#include "stok/game/module_parts.hpp"
#include "stok/scene/reflection.hpp"
#include "stok/scene/world.hpp"

#include <glm/geometric.hpp>

#include <string>

namespace {

namespace game = stok::game;

struct Button {
    float radius = 3.0f;
    std::string event = "door.open";
    std::string target = "door";
    bool once = true;
    int presses = 0;
};

void registerTypes(stok::TypeRegistry &types) {
    types.registerComponent<Button>("MyGame.Button")
        .field("radius", &Button::radius)
        .tooltip("How close the player must be")
        .field("event", &Button::event)
        .tooltip("Event that is sent when pressed")
        .field("target", &Button::target)
        .tooltip("Name of the entity that receives the event")
        .field("once", &Button::once)
        .tooltip("Works a single time")
        .field("presses", &Button::presses)
        .tooltip("How often it was used (filled in by the game)");
}

void registerSystems(stok::SystemRegistrar &systems) {
    systems.add(stok::Stage::PostSimulation, "buttons", [](stok::World &world, const stok::StageContext &) {
        if (!game::actionPressed(world, "Interact")) {
            return;
        }
        const game::EntityId player = game::find(world, "player");
        if (!game::alive(world, player)) {
            return;
        }
        for (const stok::Entity entity : world.registry().view<Button>()) {
            Button &button = world.registry().get<Button>(entity);
            const glm::vec3 here = game::position(world, static_cast<game::EntityId>(entity));
            const float distance = glm::distance(game::position(world, player), here);
            if (distance > button.radius || (button.once && button.presses > 0)) {
                continue;
            }
            ++button.presses;
            game::emit(world, button.event, game::find(world, button.target));
        }
    });
}

stok::ModulePart part{registerTypes, registerSystems};

} // namespace
```

### 5.3 Reading the button

```cpp
std::string event = "door.open";
std::string target = "door";
```
Two text fields. Because they are data, you choose in the Inspector **which message** a button sends and **who receives**
it. The same component can open a door, start an alarm, or switch on a light. This is the idea of a component: *reusable data*.

```cpp
if (!game::actionPressed(world, "Interact")) { return; }
```
`actionPressed` is true in the one tick in which the key goes **down** (not while it is held). `"Interact"` is the name of
an **action** from the project's input settings (File > Project Settings > Input; bound to **E** by the template). Code asks
for the action, never for the key, so players can rebind keys without anyone touching code. `return` inside the lambda leaves
the system for this tick, so on the 59 ticks per second where nobody pressed anything, the button costs almost nothing.

```cpp
const game::EntityId player = game::find(world, "player");
if (!game::alive(world, player)) { return; }
```
`find` searches the scene for the entity with that **Name** (the one shown in the hierarchy) and gives its id, or `NO_ENTITY`
if there is none. `alive` checks the id is real. A typo in the name means the button silently does nothing, which is why the
troubleshooting list below mentions it first.

```cpp
const glm::vec3 here = game::position(world, static_cast<game::EntityId>(entity));
const float distance = glm::distance(game::position(world, player), here);
```
`glm::distance(a, b)` is the straight-line distance in meters between two points. If you ever wonder why `radius` is a number
of meters: this is where it is used.

```cpp
if (distance > button.radius || (button.once && button.presses > 0)) { continue; }
```
Two reasons to skip this button: too far away, **or** (`||`) it is a one-time button that was used already. `continue` means
"skip to the next entity in the loop". Writing the *skip* conditions first and leaving the real work at the end keeps the
nesting flat.

```cpp
++button.presses;
game::emit(world, button.event, game::find(world, button.target));
```
Counts the press, then sends the message `door.open`, with the entity called `door` as its subject. In 5.1 that subject
arrives as the `subject` parameter of the handler, which then flips the `open` flag on it. Notice that the Button file knows
nothing about doors, and the Door file knows nothing about buttons.

### 5.4 Place it and play

1. Build (Ctrl+B).
2. **Entity > Add > Cube**: name `button`, position `2, 1, -2.75`, scale `0.3, 0.3, 0.1`.
3. **Add Component > MyGame.Button**. Check `target` says `door` (the exact name of your door, case counts).
4. Ctrl+S, **Play**, walk up to the plate, press **E**. The door slides up.

Try this: add a second door named `door2` and a second button with `target` `door2`. Both work independently with
no code change. That is the payoff of data in components.

---

## 6. When something goes wrong

| What you see | Why, and the fix |
|---|---|
| The Console shows a red line like `door.cpp(42): error C2065: 'foo': undeclared identifier` | **Double-click** it: the file opens at that line. The text after `error` says what is wrong; the usual causes are a typo, a missing `#include`, a missing `;`, or a missing `game::`. Fix, Ctrl+B again. |
| `unreferenced parameter` / `C4100` | A parameter has a name that is not used. Delete the name: `const stok::StageContext &` instead of `... &context`. (The project compiles with warnings as errors on purpose.) |
| `conversion from 'double' to 'float'` | Add `static_cast<float>(...)`, like in the examples. |
| Ctrl+B says the editor is not an installed SDK | You started the editor from the engine's build folder. Start it from the SDK's `bin` folder. |
| The component is missing in **Add Component** | The build did not finish, or the string in `registerComponent` is different from what you search for. |
| Play: the button does nothing | In order: (1) is the player entity named exactly `player`? (2) does `target` equal the door's name? (3) is the distance under `radius`? (4) does Project Settings > Input contain `Interact`? (5) `presses` already 1 and `once` ticked? Untick `once` or reset. |
| The door opens but looks stuck inside the wall | `closedY` does not match its `position.y`. |
| Nothing at all changed after editing code | You did not build (Ctrl+B), or the build failed (look at the status bar and Console). |

Tip: when unsure which line runs, put `STOK_LOG_INFO` messages into your code (see the existing code in the engine for the
form) or watch values in the Inspector during Play, as you did with `seconds`, `angle` and `progress`.

---

## 7. How other engines do this

The same problem ("run my rule for every door, every frame") is solved in different shapes. Short overview:

| | Where your logic lives | How the door would look |
|---|---|---|
| **Unity** | Inside the thing. A `MonoBehaviour` class is attached to a GameObject and has `Update()`; the object's data and its code are one unit. | `class Door : MonoBehaviour { public bool open; void Update() { ... } }`, and one `Update` call per door object per frame. |
| **Unreal** | Inside the thing, too: an `Actor` with Components, and `Tick(DeltaTime)`. Designers often use **Blueprints** (visual scripts) instead of C++. | `ADoor::Tick(float DeltaTime)` or a Blueprint with a Timeline node. |
| **Godot** | Inside the thing: a script attached to a node (`_process(delta)`), and **signals** for messages. | `func _process(delta): ...`; a button node emits a `pressed` signal that the door node is connected to. |
| **Stokbrot (this engine)** | **Outside the thing.** Entities are only ids, components are only data, systems are functions over all matching entities. This is called **ECS** (entity component system). | what you just wrote. |

What is the same: everything is driven by a loop with a time step (`dt`/`DeltaTime`/`delta`), things have a transform you
move, input is mapped to named actions (Unity's Input System, Unreal's Enhanced Input, Godot's InputMap), and two objects talk
through messages instead of knowing each other (Unity `UnityEvent`/C# events, Unreal delegates, Godot signals, here `emit`
and `onEvent`).

What is different, and why this engine is built that way:

* **Data and behavior are separated.** In Unity you cannot "run the door logic for all doors" without calling each object's
  `Update`; here one system loops through a tight list of plain data, which is cache-friendly and simple to save/load and to
  inspect (the editor can show any component without code, because the data is described by reflection).
* **Behavior is shared, not per-instance.** There is one `doors` function, not 10 door scripts. Adding "only the Door entities
  within 20 meters tick" later means changing one place.
* **Hot reload is cheap.** Components are plain data, so a rebuild swaps the systems and keeps the values (you saw `progress`
  survive Ctrl+B). Engines with objects that own their code have to serialize, destroy and rebuild their objects.
* **The cost** is that a rule that belongs to *one* object ("this boss does this unique thing") takes a small component just for
  it, where Unity or Godot lets you write a one-off script. For the many identical things in a game (doors, pickups, enemies,
  bullets), ECS is the better fit.

Engines that use the ECS shape: Unity DOTS/ECS, Bevy (Rust), Flecs, Unreal Mass. This engine uses EnTT, a C++ library for it.

---

## Where to go next

* Show a text prompt when the player is near the button: the UI and `uiSetValue` in [TUTORIAL_DOOR_FULL.md](TUTORIAL_DOOR_FULL.md)
  Part F.
* `game::after(world, 2.0, [..]{ ... })` runs a function in 2 seconds; `game::every` repeats it. Use it to close the door again
  after a delay (remember timers are code too: re-register after a reload).
* `game::playSound(world, "name", position)` for a door sound.
* Make the door ease in and out instead of moving at constant speed: replace `door.progress` in the position with a smoothstep
  of `progress / openHeight`.
* Export a build: [TUTORIAL_DOOR_FULL.md](TUTORIAL_DOOR_FULL.md) Part I.
