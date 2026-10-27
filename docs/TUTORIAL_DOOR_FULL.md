# Tutorial: your first game, from nothing to an exported door

This tutorial teaches the editor and the whole process. You build a small room with a door in **small steps**; after
each step you run something and see a result. Code is added in three stages (the door, then the button, then the
popup), each explained, so you know what every line is for. At the end you export a folder and a zip that run on
another PC.

What you will do:

| Part | What you learn |
|---|---|
| A | Set up: SDK, create a project, tour of the editor |
| B | Entities, components, cubes, colliders, duplicate, rename, light |
| C | A player you can walk with (input settings, character, camera) |
| D | The door in C++ (stage 1): Code > New Component, Build Code, reload |
| E | A button that opens it (stage 2: events) |
| F | A hint and a popup (stage 3: UI) |
| G | A second scene, the start scene, switching between scenes |
| H | Play in the editor, Play Standalone, problems |
| I | Export |

Paths: the SDK is in `C:\stokbrot-sdk`, your projects in `C:\games`. Change them if yours differ.

---

## Part A: set up

### A1. The SDK and the shell

The **SDK** is the engine without its source: `stok_editor.exe`, `stok_player.exe`, the headers and a CMake package, all
in one folder. How to build and install it is in the first section of [SDK.md](SDK.md). Two things that went wrong
before:

* Use an **x64** Visual Studio shell: *x64 Native Tools Command Prompt for VS 2022*, or in PowerShell
  `& "<VS>\Common7\Tools\Launch-VsDevShell.ps1" -Arch amd64 -HostArch amd64`. A plain "Developer PowerShell" may give you a
  32-bit compiler, and the build then fails. Configure with `cmake --preset release --fresh` after switching.
* Run `cmake --install build/release --prefix C:\stokbrot-sdk` from the **repository root**.

Check: `C:\stokbrot-sdk\bin\stok_editor.exe` exists.

### A2. Create the project

```
C:\stokbrot-sdk\bin\stok_editor.exe --new-project DoorRoom --dir C:\games --template game_code
```

(You can also start the editor without arguments and use **File > New Project**.) The template "Empty with C++ code"
makes `C:\games\DoorRoom`:

| Path | What it is |
|---|---|
| `DoorRoom.stokproj` | the project file: name, start scene, name of the game module |
| `scenes\main.scene` | a scene (JSON text) with a camera and a sun |
| `config\input.json` | key bindings (edit them in Project Settings > Input) |
| `code\CMakeLists.txt`, `code\src\module.cpp`, `code\src\spin.cpp` | your C++ game code: every `.cpp` in `code\src` is part of the module |

UI and sounds you add later; the folders are created when needed.

### A3. Open it and look around

Start `C:\stokbrot-sdk\bin\stok_editor.exe`. In the project browser type `C:\games\DoorRoom\DoorRoom.stokproj`
(or pick it under **Recent projects**) and open it.

* **Hierarchy** (left): all entities of the scene. Now: `Main Camera`, `Sun`.
* **Viewport** (middle): the scene. Hold the **right mouse button** and use **W A S D** (**E/Q** up/down, **Shift** faster)
  to fly. Click an entity to select it; **F** moves the camera to the selection.
* **Inspector** (right): the components of the selected entity. Click `Sun` and look at it.
* **Asset browser / Console** (bottom): files of the project; log messages. Console > Log shows what the engine does.
  It should say `game module DoorRoom` once the code is built (Part D), not yet.
* **Menus:** File (scenes incl. Rename/Delete Scene, settings, Play Standalone, Export), Edit (undo), **Code** (New Component, Build Code), Entity, View.
* **Hierarchy** is a tree like the VS Code explorer: arrows fold children, the search box filters, and a new entity starts in rename (type a name, Enter).
* **Snapping:** the magnet in the viewport toolbar snaps Move (0.5 m), Rotate (15 degrees) and Scale (0.1); hold **Ctrl** while dragging to flip it for one drag.

Undo is **Ctrl+Z**, redo **Ctrl+Y**, save **Ctrl+S**. Save often: Stop after Play does not save for you.

---

## Part B: entities, components, a room

**An entity is just a thing in the scene with a name. What it is and does comes from its components.** A *Transform*
says where it is (position, rotation in degrees, scale), a *MeshRenderer* draws a shape, a *Collider* makes it solid, a
*Light* lights. You build everything by adding components to entities.

### B1. Your first cube

1. Menu **Entity > Add > Cube** (or **+ Entity** in the Hierarchy, same list). *You see:* a `Cube` appears, selected, in the
   Hierarchy and in the viewport. The Inspector shows **Name**, **Transform**, **MeshRenderer**.
2. Rename it: press **F2** (or right click > Rename), type `floor`, **Enter**.
3. In **Transform** set `position` to `0, -0.5, -2` and `scale` to `12, 1, 14`.
   Type a number by **Ctrl+click** on the box, then **Enter**; with three boxes press **Tab** for the next one.
   Leave the small lock next to `scale` unchecked, or one number changes all three.
4. **Add Component > Collider** (bottom of the Inspector). Nothing visible changes, but it is solid now. The default box
   (`halfExtents` 0.5 0.5 0.5) fits a cube exactly, and scale stretches it with the cube.
5. **Ctrl+S**.

The units are **meters**, y is up. So the floor is a slab 12 by 14 m, 1 m thick, whose top is at y = 0.

### B2. Duplicate instead of typing everything

Walls are cubes too. Make the left wall once, duplicate for the right:

1. **Entity > Add > Cube**, name `wall_left`, position `-3.5, 1.5, -3`, scale `5, 3, 0.4`, add **Collider**.
2. With it selected press **Ctrl+D** (Entity > Duplicate). The copy has the same components and values.
3. Rename the copy to `wall_right` (F2) and set only its `position.x` to `3.5`.

*You see:* two walls with a 2 m gap between them (x from -1 to 1), 3 m high.

### B3. The door body

Duplicate `wall_left` once more, name it `door`, position `0, 1.5, -3`, scale `2, 3, 0.4`. It closes the gap.
Leave it for now; the code that moves it comes in Part D.

### B4. Light

Select `Sun` (made by the template). Look at its **Light** component: `kind` Directional, `intensity`, `castsShadows`.
Its **rotation** is what aims it. Try `rotation x = -45`. The scene has shadows now. Without any light a scene is dark.
(Also check **Main Camera**: that is the camera of the editor-less game. We replace it in Part C.)

### B5. Components you will meet

Hover a field and read the tooltip. A field that is greyed out is filled in by the game while it runs. Clicking
**Add Component** lists all components, including those you write yourself in C++ (they appear after Part D).

Save: **Ctrl+S**.

---

## Part C: a player

The engine knows two things for a first person game: a **CharacterController** (a capsule that walks, jumps and
collides) and a **PlayerCamera** (a camera that follows it and turns with the mouse).

### C1. Key bindings

The engine reads keys only from the project's `config\input.json`, which lists actions by name (the game asks "is `Interact`
pressed" and never mentions a key). The template already contains one with Move, Look, Jump, Run, Crouch, Interact and Pause.
To look at or change it: **File > Project Settings... > Input**. Every action has its bindings; **+ Binding** waits for a key or
mouse button you press, **X** removes one, **+ Action** adds an action. Leave it as it is for this tutorial.

### C2. The player entity

1. **Entity > Add > Empty**, rename to `player`. Position `0, 0, -1`: this is where the **feet** are.
   (The name matters later: the button looks for an entity called exactly `player`.)
2. **Add Component > CharacterController**, tick **playerControlled**. Now the keys move it.
3. **Entity > Add > Empty**, name `eye`, position `0, 1.6, -1` (eye height).
4. **Add Component > Camera** (set `fovY` to 1.2) and **Add Component > PlayerCamera**.
5. Delete `Main Camera` (select, **Delete**): two cameras would fight over the screen. If both are `active`, the last one wins; one
   camera is simplest.
6. **Ctrl+S**.

### C3. Try it: Play

Press **Play** in the toolbar. *You see:* the game view; click into the viewport so it captures the mouse. Walk with
**W A S D**, look with the mouse, **Space** jumps, you cannot walk through walls and the door. **Esc** releases the
mouse, **Stop** ends. After Stop the scene is exactly as before (edits made while playing are lost on purpose).

Nothing visible when you press Play? Check there is exactly one active Camera and the player is above the floor.

---

## Part D: the door in code (stage 1)

Up to now you used only what the engine has. A door that slides is *your game*, so you write a **component** (its data) and
a **system** (code that runs every tick).

### D1. A new component

1. **Code > New Component...**. Name `Door`. Click **+ Field** five times and add: `open` (bool), `closedY` (float), `openHeight`
   (float), `speed` (float), `progress` (float). **Create**.
2. The editor writes `code\src\door.cpp` and opens it (in VS Code when `code` is on your PATH, else in the default program). It
   holds the struct, its registration and an empty system with the comment `your code here`. You never edit `module.cpp` or
   CMake: every `.cpp` in `code\src` joins the module by itself (`stok::ModulePart`, decision 115).

The generated file is a good start. For this tutorial replace **the whole `door.cpp`** with the finished version (defaults, tooltips
and the movement):

```cpp
#include "stok/game/module_parts.hpp"
#include "stok/game/gameplay.hpp"
#include "stok/scene/reflection.hpp"
#include "stok/scene/world.hpp"

#include <glm/glm.hpp>

#include <algorithm>

namespace {

namespace game = stok::game;

struct Door {
    bool open = false;
    float closedY = 0.0f;
    float openHeight = 3.0f; // meters
    float speed = 2.0f;      // meters per second
    float progress = 0.0f;   // meters opened so far
};

void registerTypes(stok::TypeRegistry &types) {
    types.registerComponent<Door>("DoorRoom.Door")
        .field("open", &Door::open)
        .tooltip("Tick to open the door")
        .field("closedY", &Door::closedY)
        .tooltip("Height of the shut door: the same number as Transform.position.y")
        .field("openHeight", &Door::openHeight)
        .tooltip("Meters it slides up")
        .field("speed", &Door::speed)
        .tooltip("Meters per second")
        .field("progress", &Door::progress)
        .tooltip("Meters opened now (filled in by the game)");
}

void registerSystems(stok::SystemRegistrar &systems) {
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

} // namespace

stok::ModulePart part{registerTypes, registerSystems};
```

How to read it:

* `struct Door` is plain data: that is a component. No code in it.
* `registerTypes` tells the editor and the scene files that `DoorRoom.Door` exists and which fields it has. Names get the
  project prefix. Each `.field(...)` shows up in the Inspector; `.tooltip(...)` is the hover text.
* `registerSystems` adds a function that the engine calls every tick, in the stage **PostSimulation** (after physics).
  It loops over all entities that have a `Door`, moves `progress` toward the target by `speed * dt` (`dt` = seconds
  of this tick), and puts the entity at `closedY + progress`.
* `stok::ModulePart part{...}` hands both functions to the module. `module.cpp` collects every part.

### D2. Build it

**Code > Build Code** (or **Ctrl+B**). The first build configures CMake (it finds Visual Studio's C++ tools itself, no special
shell needed) and takes a minute. The Console shows the compiler output. *You see:* `Build finished, module reloaded.` in the
status bar. Errors are red lines with file and line: **double-click** one to open the file at that line, fix, **Ctrl+B** again.

The editor reloads the module by itself when you are not in Play (values of existing components are kept); no restart. Builds need
the installed SDK (the editor must start from `C:\stokbrot-sdk\bin`); an editor started from the engine's own build folder says so.

### D3. Put it on the door

Console > Log: `game module DoorRoom`. Select `door`, **Add Component >
DoorRoom.Door** (and, so physics follows the movement, **Add Component > RigidBody** with `kind` = **Kinematic**: a
door that moves but is not pushed around). Set **closedY = 1.5**: the Transform's y of the shut door. (The system puts the
door at closedY + progress, so closedY must be the y you placed it at, or it jumps.)

### D4. See it move

Press **Play**, stop in front of the door. Nothing happens yet. In the Inspector of `door` tick **open** while playing
(edits during Play are allowed, they are just lost at Stop): the door rises 3 m at 2 m/s and you can walk through the
gap. Stop. You just tested a system by hand.

---

## Part E: the button (stage 2: events)

Ticking a box is not a game. We want: stand near a plate, press **E**, the door opens. Two parts: a **Button**
component, and a *message* from the button to the door. The engine has **events** for that: `emit(world, name, receiver)` sends,
`onEvent(world, name, function)` listens. The two sides know only the event name.

### E1. The code

In `door.cpp` make these changes (or replace the whole file with the full one in Part F, which includes
everything):

Below `struct Door` add:

```cpp
struct Button {
    float radius = 3.0f;
    std::string event = "door.open";
    std::string target = "door";
    bool once = true;
    int presses = 0;
};
```

and add `#include <cstdint>` and `#include <string>` at the top. In `registerTypes` after the Door registration add:

```cpp
    types.registerComponent<Button>("DoorRoom.Button")
        .field("radius", &Button::radius)
        .tooltip("How close the player must be")
        .field("event", &Button::event)
        .tooltip("Event sent when pressed")
        .field("target", &Button::target)
        .tooltip("Name of the entity that receives the event")
        .field("once", &Button::once)
        .tooltip("Works a single time")
        .field("presses", &Button::presses)
        .tooltip("How often it was used (filled in by the game)");
```

Before `registerSystems` add the button logic:

```cpp
void updateButtons(stok::World &world) {
    const game::EntityId player = game::find(world, "player");
    if (!game::alive(world, player) || !game::actionPressed(world, "Interact")) {
        return;
    }
    for (const stok::Entity entity : world.registry().view<Button>()) {
        Button &button = world.registry().get<Button>(entity);
        const float distance =
            glm::distance(game::position(world, player), game::position(world, static_cast<game::EntityId>(entity)));
        if (distance <= button.radius && !(button.once && button.presses > 0)) {
            ++button.presses;
            game::emit(world, button.event, game::find(world, button.target));
        }
    }
}
```

and in `registerSystems`, before the `"doors"` system, add:

```cpp
    systems.add(stok::Stage::PreSimulation, "door_handlers", [](stok::World &world, const stok::StageContext &) {
        static uint32_t seen = UINT32_MAX;
        if (game::callbacksStale(world, seen)) { // handlers are code: register them again after every reload
            game::onEvent(world, "door.open", [&world](game::EntityId subject) {
                if (game::alive(world, subject)) {
                    if (Door *door = world.registry().try_get<Door>(static_cast<stok::Entity>(subject))) {
                        door->open = true;
                    }
                }
            });
        }
    });
    systems.add(stok::Stage::PostSimulation, "buttons", [](stok::World &world, const stok::StageContext &) { updateButtons(world); });
```

In the `"doors"` system replace `p.y = door.closedY + door.progress;` with the soft version:

```cpp
            const float t = door.openHeight > 0.0f ? std::clamp(door.progress / door.openHeight, 0.0f, 1.0f) : 1.0f;
            p.y = door.closedY + (door.openHeight > 0.0f ? door.openHeight * t * t * (3.0f - 2.0f * t) : door.progress);
```

(smoothstep: the door starts and stops gently instead of at constant speed.)

What it does:

* `find(world, "player")` looks up an entity by its **Name**. That is why names matter.
* `actionPressed(world, "Interact")` is true in the tick where **E** goes down (the binding from Part C).
* The button measures the distance to the player; if close enough it counts the press and `emit`s `door.open` to the entity
  named `target`.
* The handler in **door_handlers** sets `open` on the receiver. `callbacksStale` is true on the first tick and after
  every code reload: handlers and timers belong to the old code, so you register them again then.

### E2. Build, place the button

Build (**Ctrl+B**); the module reloads.

1. **Entity > Add > Cube**, name `button`, position `2, 1, -2.75`, scale `0.3, 0.3, 0.1` (a small plate on the right wall,
   facing you; no collider needed).
2. **Add Component > DoorRoom.Button**: `radius` 3, `event` `door.open`, `target` `door` (**the exact name of your
   door**, case counts), `once` ticked.
3. **Ctrl+S**, **Play**, walk to the plate, press **E**. The door slides up.

If it does nothing: [Troubleshooting](#part-h-play-it-and-fix-it).

---

## Part F: a hint and a popup (stage 3: UI)

The UI is made of small documents (`.rml`, like HTML) and a stylesheet (`.rcss`, like CSS). The game shows and hides
documents by name and changes the text of elements by their id.

### F1. The files

Create the folder `ui` and in it:

**`ui\fonts\`**: text needs a font. Copy a TrueType file in: `copy C:\Windows\Fonts\arial.ttf ui\fonts\arial.ttf`.

**`ui\prompt.rml`**

```xml
<rml>
<head>
    <title>Button prompt</title>
    <link type="text/rcss" href="popup.rcss"/>
</head>
<body>
    <div id="prompt_box"><span id="prompt_text">Press E to use</span></div>
</body>
</rml>
```

**`ui\popup.rml`**

```xml
<rml>
<head>
    <title>Button popup</title>
    <link type="text/rcss" href="popup.rcss"/>
</head>
<body>
    <div id="popup_box"><span id="popup_text">Door opened</span></div>
</body>
</rml>
```

**`ui\popup.rcss`**

```css
div {
    display: block; /* RmlUi has no default stylesheet: a div is inline until told otherwise */
}
body {
    font-family: "Arial";
    font-size: 28dp;
    color: #f2f2f2;
    width: 100%;
    height: 100%;
}
#prompt_box {
    position: absolute;
    left: 50%;
    top: 62%;
    width: 360dp;
    margin-left: -180dp;
    padding: 8dp;
    text-align: center;
    background-color: #000000a0;
    color: #ffd24a;
}
#popup_box {
    position: absolute;
    left: 50%;
    top: 20%;
    width: 480dp;
    margin-left: -240dp;
    padding: 14dp;
    text-align: center;
    background-color: #0a0f18e0;
    border-width: 2dp;
    border-color: #ffd24a;
}
```

### F2. The final code

Replace `door.cpp` completely with this (stages 1 and 2 plus the UI; the button now has `message`, `prompt`, `seconds`):

```cpp
#include "stok/game/module_parts.hpp"
#include "stok/game/gameplay.hpp"
#include "stok/scene/reflection.hpp"
#include "stok/scene/world.hpp"

#include <glm/glm.hpp>

#include <algorithm>
#include <cstdint>
#include <string>

namespace {

namespace game = stok::game;

struct Door {
    bool open = false;
    float closedY = 0.0f;
    float openHeight = 3.0f; // meters
    float speed = 2.0f;      // meters per second
    float progress = 0.0f;   // meters opened so far
};

struct Button {
    float radius = 3.0f;
    std::string event = "door.open";
    std::string target = "door";
    std::string message = "Door opened";
    std::string prompt = "Press E to use";
    float seconds = 2.5f;
    bool once = true;
    int presses = 0;
};

void registerTypes(stok::TypeRegistry &types) {
    types.registerComponent<Door>("DoorRoom.Door")
        .field("open", &Door::open)
        .tooltip("Tick to open the door")
        .field("closedY", &Door::closedY)
        .tooltip("Height of the shut door: the same number as Transform.position.y")
        .field("openHeight", &Door::openHeight)
        .tooltip("Meters it slides up")
        .field("speed", &Door::speed)
        .tooltip("Meters per second")
        .field("progress", &Door::progress)
        .tooltip("Meters opened now (filled in by the game)");
    types.registerComponent<Button>("DoorRoom.Button")
        .field("radius", &Button::radius)
        .tooltip("How close the player must be")
        .field("event", &Button::event)
        .tooltip("Event sent when pressed")
        .field("target", &Button::target)
        .tooltip("Name of the entity that receives the event")
        .field("message", &Button::message)
        .tooltip("Popup text after the press")
        .field("prompt", &Button::prompt)
        .tooltip("Hint shown while the player is near")
        .field("seconds", &Button::seconds)
        .tooltip("How long the popup stays")
        .field("once", &Button::once)
        .tooltip("Works a single time")
        .field("presses", &Button::presses)
        .tooltip("How often it was used (filled in by the game)");
}

void updateButtons(stok::World &world) {
    static uint32_t seen = UINT32_MAX;
    static bool promptShown = false;
    static std::string promptText;
    static game::TimerId popupTimer = 0;
    if (game::callbacksStale(world, seen)) { // first run and after a code reload: old documents and timers are gone
        promptShown = false;
        promptText.clear();
        popupTimer = 0;
        game::uiHide(world, "prompt");
        game::uiHide(world, "popup");
    }
    const game::EntityId player = game::find(world, "player");
    stok::Entity best = entt::null;
    float bestDistance = 1e30f;
    if (game::alive(world, player)) {
        for (const stok::Entity entity : world.registry().view<Button>()) {
            const Button &button = world.registry().get<Button>(entity);
            const float distance =
                glm::distance(game::position(world, player), game::position(world, static_cast<game::EntityId>(entity)));
            if (distance <= button.radius && distance < bestDistance && !(button.once && button.presses > 0)) {
                best = entity;
                bestDistance = distance;
            }
        }
    }
    const bool wantPrompt = best != entt::null;
    if (wantPrompt && world.registry().get<Button>(best).prompt != promptText) {
        promptText = world.registry().get<Button>(best).prompt;
        game::uiSetText(world, "prompt", "prompt_text", promptText);
    }
    if (wantPrompt != promptShown) {
        promptShown = wantPrompt;
        wantPrompt ? game::uiShow(world, "prompt") : game::uiHide(world, "prompt");
    }
    if (!wantPrompt || !game::actionPressed(world, "Interact")) {
        return;
    }
    Button &button = world.registry().get<Button>(best);
    ++button.presses;
    game::emit(world, button.event, game::find(world, button.target));
    game::cancel(world, popupTimer);
    game::uiSetText(world, "popup", "popup_text", button.message);
    game::uiShow(world, "popup");
    popupTimer = game::after(world, button.seconds, [&world] { game::uiHide(world, "popup"); });
}

void registerSystems(stok::SystemRegistrar &systems) {
    systems.add(stok::Stage::PreSimulation, "door_handlers", [](stok::World &world, const stok::StageContext &) {
        static uint32_t seen = UINT32_MAX;
        if (game::callbacksStale(world, seen)) { // handlers are code: register them again after every reload
            game::onEvent(world, "door.open", [&world](game::EntityId subject) {
                if (game::alive(world, subject)) {
                    if (Door *door = world.registry().try_get<Door>(static_cast<stok::Entity>(subject))) {
                        door->open = true;
                    }
                }
            });
        }
    });
    systems.add(stok::Stage::PostSimulation, "buttons", [](stok::World &world, const stok::StageContext &) { updateButtons(world); });
    systems.add(stok::Stage::PostSimulation, "doors", [](stok::World &world, const stok::StageContext &context) {
        for (const stok::Entity entity : world.registry().view<Door>()) {
            Door &door = world.registry().get<Door>(entity);
            const float target = door.open ? door.openHeight : 0.0f;
            const float step = door.speed * static_cast<float>(context.dt);
            door.progress += std::clamp(target - door.progress, -step, step);
            const game::EntityId id = static_cast<game::EntityId>(entity);
            glm::vec3 p = game::position(world, id);
            // smoothstep: the door starts and stops softly
            const float t = door.openHeight > 0.0f ? std::clamp(door.progress / door.openHeight, 0.0f, 1.0f) : 1.0f;
            p.y = door.closedY + (door.openHeight > 0.0f ? door.openHeight * t * t * (3.0f - 2.0f * t) : door.progress);
            game::setPosition(world, id, p);
        }
    });
}

} // namespace

stok::ModulePart part{registerTypes, registerSystems};
```

New in this stage: `uiShow` / `uiHide` show and hide a document by its file name (`prompt` = `ui\prompt.rml`);
`uiSetText(doc, elementId, text)` changes text; `after(seconds, function)` runs something later (here: hide the
popup) and `cancel` stops such a timer (pressing twice does not hide the second popup early).

### F3. Build, try

Build (**Ctrl+B**), select `button` and look at the new fields (`message`, `prompt`,
`seconds`; change them if you like). **Ctrl+S**, **Play**: walk close to the plate: *"Press E to use"* in the lower middle;
press **E**: the hint goes, *"Door opened"* appears at the top for 2.5 s, the door slides up.

---

## Part G: more than one scene

A **scene** is one `.scene` file: a level, a menu, a test room. A project has many; the editor edits one at a time.

### G1. Make a second scene

1. **File > New Scene**, type `scenes/outside.scene`, **Save**. *You see:* an empty Hierarchy and the new name in
   the viewport toolbar.
2. Build something small: **Entity > Add > Cube** `ground` (scale `20, 1, 20`, position `0, -0.5, 0`, **Collider**), a
   `Sun` (**Empty** + **Light** directional, rotation x -45) and an exit: one more cube `exit` at `0, 1, -5`.
   Ctrl+S.
3. Go back with the scene dropdown in the viewport toolbar, or **File > Open Scene...**. The editor asks to save if
   something is unsaved.

Tip: to copy entities between scenes, build them in one, **Save Scene As...** under another name, and then change it.

### G2. The start scene

The scene a game opens first is `startScene` in the project: **File > Project Settings...**, drop-down **Start scene**, pick
`scenes/main.scene` (use whichever scene you want players to meet first), **Save**. It is stored in `DoorRoom.stokproj`
and is used by the player and by the exported game.

### G3. Which scene runs when

* **Play** (editor) and **Play Standalone** run the scene that is open in the editor now.
* The player started alone (`stok_player.exe --project C:\games\DoorRoom`, or the exported game) opens `startScene`; with
  `--scene C:\games\DoorRoom\scenes\outside.scene` it opens that file instead.
* **Honest limit:** a running game cannot yet load another scene by itself (the game façade has no "load scene" call).
  Changing levels in game is the next engine feature; until then, build a whole game in one scene, or use the
  `--scene` option for testing other scenes.

---

## Part H: play it and fix it

### H1. Two ways to play

| | Play | Play Standalone |
|---|---|---|
| Where | inside the editor window | its own window: the real `stok_player.exe` |
| Starts | instantly, runs the open scene | saves the scene, starts the player, which loads the project like the shipped game |
| Use for | quick tests | what the game really looks like (resolution, UI scale, startup) |

Play Standalone: File menu or the toolbar (it shows *Standalone running* with a Stop button while the window is open). The
player window stays hidden until it draws its first frame, so there is no grey "Not Responding" window while it loads.

### H2. Troubleshooting

| Problem | Cause and fix |
|---|---|
| `DoorRoom.Door` / `.Button` are not in **Add Component** | The editor did not load the dll. Console > Log: `<name>.dll does not exist` or no `game module DoorRoom` line. Build it (**Ctrl+B**) so that `DoorRoom.dll` is in `C:\stokbrot-sdk\bin`; the editor loads it after the build. |
| Ctrl+B says the editor is not an installed SDK | You started the editor from the engine's build folder. Start `stok_editor.exe` from the SDK's `bin` (A1). |
| Ctrl+B says Visual Studio's C++ tools were not found | Install "Desktop development with C++" (Build Tools are enough). |
| Build errors about the SDK package or the architecture | Delete `code\build` and press Ctrl+B again; the SDK must be a 64 bit Release install. |
| The engine refuses the module (other build flavour) | Build the module in **Release** against a Release SDK. |
| Everything is a checkerboard | That is the stand-in drawn for cubes without a model; fine. Nothing at all visible: `scale` not 0, press **F**. |
| Prompt never appears | Player entity not named exactly `player`, or you are farther than `radius` (distance to the button's center, including height), or `once` is ticked and the button was used (`presses`). |
| Prompt box without text | No font: put a `.ttf` in `ui\fonts\` and make `font-family` in `popup.rcss` its family name. |
| **E** does nothing | `config\input.json` has no `Interact`; `target` is not the door's exact name; the door has no `DoorRoom.Door`. |
| WASD does nothing | `config\input.json` is missing, or `playerControlled` is not ticked. |
| You walk through the door | The door needs a **Collider** and a **RigidBody** with `kind` **Kinematic**. |
| The door jumps to a wrong height at the start | `closedY` must equal the door's `position.y`. |
| I changed the C++ code | Ctrl+B. The editor reloads the module; a running player reloads the dll by itself. |
| Black window with a loading cursor that wakes up after closing the editor | Old editor build (it did not read the player's output). Update the SDK. |
| I want to remove a scene or asset | File > Delete Scene... / right-click an asset > Delete. Both go to the Recycle Bin, so you can restore them. |

---

## Part I: export

1. Save the scene (**Ctrl+S**) and set the start scene (G2).
2. Build the module in **Release** (D2): `DoorRoom.dll` has to exist next to the exe.
3. **File > Export Game...**, type a folder that does not exist or is empty, for example `C:\games\export\DoorRoom`,
   click **Export**. The Console shows the progress: it cooks the assets, packs everything the game reads (scenes, UI,
   input, sounds) into one `DoorRoom.stokpak`, copies the player, the engine DLL and your game module, and writes a
   zip next to the folder (`C:\games\export\DoorRoom.zip`).
4. Open the folder: `stok_player.exe` starts the game. It works from a read-only location and does not need the SDK
   or the editor.

By hand, the same: `C:\stokbrot-sdk\bin\stok_cooker.exe export --project C:\games\DoorRoom --out C:\games\export\DoorRoom --zip`.

**Test it:** move the folder (or unzip the zip) somewhere else, rename the SDK folder temporarily, and double-click
`stok_player.exe`. *You see:* the room, the walking, the hint, the door.

**Another PC:** the export already contains the Visual C++ runtime DLLs, so nothing has to be installed. The PC needs a graphics card with Vulkan 1.3
and a current driver. (The player shows a message with the reason if it cannot start; crash reports with a `.dmp` file go to
`%APPDATA%\Stokbrot\crashes`.)

---

## What you learned (and where to go next)

* The vocabulary: **entity**, **component**, **system**, **event**, **scene**, **project**, **module**.
* The loop: edit in the editor (save with Ctrl+S) / edit code (Ctrl+B, the module reloads) / test with Play or Play Standalone / export.
* Where things live:

| What | Where |
|---|---|
| scenes | `scenes\*.scene` |
| code | `code\src\*.cpp` (one file per component, added with Code > New Component) |
| key bindings | `config\input.json` |
| UI | `ui\*.rml`, `ui\*.rcss`, `ui\fonts\*.ttf` |
| the project file (start scene, module name) | `DoorRoom.stokproj` |

Next: the sample project `projects/fps_game` (weapons, enemies, sounds, menus) in the repository; [EDITOR_GUIDE.md](EDITOR_GUIDE.md)
for all panels and shortcuts; [SDK.md](SDK.md) for the build setup.
