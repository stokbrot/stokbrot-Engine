# Tutorial: a door that opens when you press a button (from a new project)

You will start from nothing: a new project, a little game code (a **Door** and a **Button**, about 120 lines of C++ that
you copy), and then build the level in the editor. When you walk up to the button a hint ("Press E to use") appears;
press **E** and the door slides open (smooth start and stop) while a text box ("Door opened") pops up for a few seconds.

![The finished demo: door half open, popup visible](tutorial/door_demo.png)

The `fps_game` project in this repository contains the same door and button (scene `projects/fps_game/scenes/door_demo.scene`);
use it at the end to compare. Everything in this tutorial happens in your own project folder, not in the repository.

## 0. Before you start (read this once)

* You need the **SDK** (the engine without its source): follow the first section of [SDK.md](SDK.md), which builds
  and installs it to a folder. This tutorial calls that folder `C:\stokbrot-sdk`. Windows 11, Visual Studio 2022,
  CMake 3.24 or newer, Ninja. Run the commands below in a **Developer PowerShell for VS 2022**.
* **The editor loads your game code (`DoorDemo.dll`) once, when the project opens.** After you change and rebuild
  the code, **restart the editor**. The player picks up a rebuilt dll by itself.
* The editor's **Play** button runs the game inside the editor (click in the viewport to capture the mouse, **Esc**
  releases it). **Play in Player** (File menu or toolbar) saves the scene and opens `stok_player.exe` in a window; use
  it for the exact look of the hint and the popup (step 16).

## 1. Create the project

```
C:\stokbrot-sdk\bin\stok_editor.exe --new-project DoorDemo --dir C:\games --template game_code
```

(Or **File > New Project** in the editor and pick "Empty with C++ code".) You now have `C:\games\DoorDemo` with
`DoorDemo.stokproj`, `scenes\main.scene` and `code\` (a `CMakeLists.txt` and `src\module.cpp` with a sample `Spin`
component). All paths below are relative to `C:\games\DoorDemo`.

## 2. The game code

Open `code\src\module.cpp` and **replace the whole file** with this. It defines the two components and the three
systems that make them work:

```cpp
#include "stok/game/game_module.hpp"
#include "stok/game/gameplay.hpp"
#include "stok/scene/reflection.hpp"
#include "stok/scene/world.hpp"

#include <glm/glm.hpp>

#include <algorithm>
#include <cstdint>
#include <string>

// The game module of DoorDemo: a Door that slides up and a Button that opens it.

namespace {

namespace game = stok::game;

// Slides up when `open` is set (by the "door.open" event or the inspector).
// Transform.y is closedY plus the eased progress, so closedY must equal the y you placed it at.
struct Door {
    bool open = false;
    float closedY = 0.0f;
    float openHeight = 3.0f; // meters
    float speed = 2.0f;      // meters per second
    float progress = 0.0f;   // meters opened so far
};

// While the entity named "player" is within `radius`, the prompt is shown; Interact (E) sends `event`
// to the entity named `target` and shows `message` in a popup.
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
    types.registerComponent<Door>("DoorDemo.Door")
        .field("open", &Door::open)
        .tooltip("Set to open the door")
        .field("closedY", &Door::closedY)
        .tooltip("Height of the shut door: the same number as Transform.position.y")
        .field("openHeight", &Door::openHeight)
        .tooltip("Meters it slides up")
        .field("speed", &Door::speed)
        .tooltip("Meters per second")
        .field("progress", &Door::progress)
        .tooltip("Meters opened now (filled in by the game)");
    types.registerComponent<Button>("DoorDemo.Button")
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

STOK_DEFINE_GAME_MODULE("DoorDemo", registerTypes, registerSystems, nullptr)
```

What is in it:

* `Door` and `Button` are plain structs; `registerTypes` makes them visible to the editor (the inspector shows
  their fields, the scene file stores them). The names get your project's prefix: `DoorDemo.Door`, `DoorDemo.Button`.
* The system **buttons** looks for the entity named `player`; if it is within `radius` of a Button, the UI document
  `prompt` is shown. On **E** (the input action *Interact*) it sends the event `door.open` to the entity called `target`
  and shows the document `popup` for `seconds`.
* The system **door_handlers** listens for `door.open` and sets `open` on the receiver. The system **doors** slides every
  open Door up by `speed` meters per second, eased with smoothstep.
* `callbacksStale` is true on the first run and after every code reload: event handlers and timers belong to the old
  code and must be registered again.

## 3. Build the code

```
cd C:\games\DoorDemo
cmake -S code -B code\build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=C:\stokbrot-sdk
cmake --build code\build
```

*You see:* `DoorDemo.dll` appears in `C:\stokbrot-sdk\bin`, next to the editor. A compile error is printed with
file and line; fix it and run the second command again.

## 4. Files the game reads

The code uses three things that a new project does not have yet. Create them (folders too):

**`config\input.json`**: the key bindings (`Interact` = E, plus walking and looking):

```json
{
  "version": 1,
  "contexts": [
    {
      "name": "gameplay", "priority": 0, "blocking": false, "enabled": true,
      "actions": [
        { "name": "Move", "type": "axis2d",
          "bindings": [ { "keys": { "up": "W", "down": "S", "left": "A", "right": "D" } } ] },
        { "name": "Look", "type": "axis2d", "clamp": false,
          "bindings": [ { "mouse": "delta", "scale": 0.003 } ] },
        { "name": "Jump", "type": "button", "bindings": [ { "key": "Space" } ] },
        { "name": "Interact", "type": "button", "bindings": [ { "key": "E" } ] }
      ]
    }
  ]
}
```

**`ui\fonts\`**: text needs a font. Copy any TrueType file there, for example
`copy C:\Windows\Fonts\arial.ttf ui\fonts\arial.ttf`. All fonts in that folder are loaded at start; the name used in
the stylesheet below is the font's own family name.

**`ui\prompt.rml`**, **`ui\popup.rml`** and **`ui\popup.rcss`**: the hint and the popup (look and place):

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

## 5. Open the project and start an empty scene

1. Run `C:\stokbrot-sdk\bin\stok_editor.exe`. In the project browser type the path
   `C:\games\DoorDemo\DoorDemo.stokproj` (or click it under **Recent projects**) and open it.
   *You see:* the Hierarchy with the template's few entities. Open **Console > Log**: it says `game module DoorDemo`.
   If not, the dll was not built (step 3) or is not in the SDK's `bin` folder.
2. Menu **File > New Scene**. A window asks for a file name; type `scenes/door.scene` and click **Save**.
   *You see:* an empty Hierarchy ("The scene is empty."), an empty viewport, and `scenes/door.scene` in the toolbar
   dropdown. Later, **Ctrl+S** saves again.
   To come back to a scene later: the dropdown in the viewport toolbar, or **File > Open Scene...**.
3. Optional: set `startScene` in `DoorDemo.stokproj` to `scenes/door.scene` so the player opens it without arguments.

## 6. The vocabulary of the editor

* **Hierarchy** (left): the list of entities. **+ Entity** makes a new one named `New Entity`; select an entity
  by clicking its name.
* **Inspector** (right): the components of the selected entity. Every new entity has **Name**, **Transform**
  (and an invisible Id). **Add Component** at the bottom opens a list.
* Typing a number: **Ctrl+click** the number box, type, press **Enter**; with a vector (x, y, z) press **Tab** to
  go to the next box. Dragging also works.
* **Rotation** is in degrees. Colors are not needed here.
* Every name you type matters: the button finds the door by its **name** (`door`), the game finds the player by
  the name `player`.
* Save often with **Ctrl+S**, undo with **Ctrl+Z**.

A **cube** is an entity with a **MeshRenderer** component whose `model` stays **empty**: the engine then draws its
built-in 1 m checkerboard cube. We stretch cubes with `Transform.scale` to make floor, walls and door. A
**Collider** with its default box (`halfExtents` 0.5 0.5 0.5) matches such a cube, so you can stand on it and
bump into it.

Entities to make (values are in the order x, y, z; leave everything not mentioned at its default):

| Name | position | scale | components |
|---|---|---|---|
| `floor` | 0, -0.5, -2 | 12, 1, 14 | MeshRenderer, Collider |
| `wall_left` | -3.5, 1.5, -3 | 5, 3, 0.4 | MeshRenderer, Collider |
| `wall_right` | 3.5, 1.5, -3 | 5, 3, 0.4 | MeshRenderer, Collider |
| `door` | 0, 1.5, -3 | 2, 3, 0.4 | MeshRenderer, Collider, RigidBody (kind Kinematic), DoorDemo.Door |
| `button` | 2, 1, -2.75 | 0.3, 0.3, 0.1 | MeshRenderer, DoorDemo.Button |
| `sun` | 0, 10, 0 | (default) | Light, rotation x = -45 |
| `player` | 0, 0, -1 | (default) | CharacterController |
| `eye` | 0, 1.6, -1 | (default) | Camera, PlayerCamera |

## 7. The floor

1. In the Hierarchy click **+ Entity**. *You see:* `New Entity` in the list, selected.
2. Inspector, component **Name**, field **Name**: click in the text box, select the text, type `floor`.
   *You see:* the Hierarchy entry now says `floor`.
3. Component **Transform**: `position` = 0, -0.5, -2 and `scale` = 12, 1, 14. Leave the small **lock** checkbox next
   to `scale` unchecked, otherwise changing one number changes the other two.
4. **Add Component > MeshRenderer**. *You see:* a checkerboard slab appears in the viewport (use the right mouse
   button + W/A/S/D to fly, **F** frames the selected entity).
5. **Add Component > Collider**. Nothing visible changes.
6. **Ctrl+S**.

## 8. The two wall pieces

Make `wall_left` and `wall_right` the same way (there is no copy and paste in the editor): **+ Entity**, name,
Transform position and scale from the table, **Add Component > MeshRenderer**, **Add Component > Collider**.

*You see:* two walls with a 2 m wide gap between them (x from -1 to 1).

## 9. The door

1. **+ Entity**, name it `door`, position 0, 1.5, -3, scale 2, 3, 0.4.
2. **Add Component > MeshRenderer**, **Add Component > Collider**.
3. **Add Component > RigidBody**, then set `kind` to **Kinematic** (a door that moves, but is not pushed by
   physics). Without it the door would move but the collision would stay behind.
4. **Add Component > DoorDemo.Door** and set (hover a field to read its tooltip):
   * `closedY` = **1.5**: the door's height when shut. *The door's Transform.y is closedY plus how far it has opened, so
     it must equal the position y you typed.*
   * `openHeight` = 3 (meters it slides up), `speed` = 2 (meters per second).
   * leave `open` unchecked, `progress` at 0.
   *You see:* the gap in the wall is closed by the door.
5. Test it once without a button: tick the `open` checkbox. The door's `progress` is only updated while the
   game runs, so nothing moves in the editor; untick it again. (To see the door move, use step 16.)

## 10. The button

1. **+ Entity**, name `button`, position 2, 1, -2.75, scale 0.3, 0.3, 0.1.
2. **Add Component > MeshRenderer** (a small plate on the right wall, facing you).
3. **Add Component > DoorDemo.Button**. Fields (hover for tooltips):

   | Field | Value | Meaning |
   |---|---|---|
   | `radius` | **3** | how close the player must be (the default 2 is a bit short here) |
   | `event` | `door.open` | the message sent when pressed |
   | `target` | `door` | the entity that receives it: **the exact name of your door** |
   | `message` | `Door opened` | the popup text; change it to anything |
   | `prompt` | `Press E to use` | the hint shown while you are close |
   | `seconds` | 2.5 | how long the popup stays |
   | `once` | checked | works one time only; untick for a button you can press again |
   | `presses` | (greyed out) | the game counts uses here |

4. **Ctrl+S**.

## 11. Light

**+ Entity**, name `sun`, position 0, 10, 0. **Add Component > Light**: `kind` = **Directional**, `intensity` 3,
tick `castsShadows`. In **Transform** set `rotation` x = **-45** (y and z 0): the light points down at an angle.
*You see:* the scene lit with shadows. (Without a light everything is dark.)

## 12. The player

The game looks for an entity named `player` (the button measures distance to it) and a camera that follows it.

1. **+ Entity**, name `player`, position 0, 0, -1. This is where the player's **feet** are.
2. **Add Component > CharacterController** and tick **playerControlled** (the keyboard now moves it).
3. Nothing else is needed: walking, looking and the camera come from the engine.
4. **+ Entity**, name `eye`, position 0, 1.6, -1. **Add Component > Camera** (fovY 1.2 is a good first person
   value, in radians) and **Add Component > PlayerCamera** (no settings needed).
5. **Ctrl+S**.

## 13. Something to look at behind the door (optional)

**+ Entity**, name `treasure`, position 0, 0.5, -6, **Add Component > MeshRenderer**. A cube behind the door.

## 14. Check the data

Your scene now has 9 entities. The file is **`scenes/door.scene`** in your project folder (text, JSON; you may open it in
a text editor but do not edit it while the editor has unsaved changes). The Hierarchy should look like
`floor, wall_left, wall_right, door, button, sun, player, eye, treasure`.

## 15. How it works (recap)

* The **buttons** system (step 2) runs every tick: the nearest unused Button within `radius` of `player` shows the document
  `prompt` (`ui\prompt.rml`) with your `prompt` text; **E** sends `door.open` to the entity called `target` and shows
  `popup` (`ui\popup.rml`) with your `message` for `seconds`.
* The **doors** system moves the entity toward `closedY + openHeight`, eased with smoothstep. Collision follows because the
  door's RigidBody is Kinematic.
* Want a sound on the press? Add `sounds\sounds.json` with a sound event and call `stok::game::playSound(world, "name", position)`
  from `updateButtons` (see `projects/fps_game/sounds/sounds.json` for the format).

## 16. Play it

Click **Play in Player** in the viewport toolbar (or File menu). It saves the scene and opens the player window. (Or
press **Play** to test inside the editor: click the viewport first, **Esc** to get the mouse back.) By hand:

```
C:\stokbrot-sdk\bin\stok_player.exe --project C:\games\DoorDemo --scene C:\games\DoorDemo\scenes\door.scene
```

* **W A S D** to walk, mouse to look. Walk to the right until the plate on the wall is within 3 m. *You see:* the hint
  "Press E to use" in the lower middle of the screen.
* Press **E**. *You see:* the hint disappears, the text box "Door opened" appears at the top for 2.5 seconds, and the
  door slides smoothly up. Walk through the gap.
* With `once` ticked, a second press does nothing and the hint does not come back.

## 17. Troubleshooting

| Problem | Cause and fix |
|---|---|
| `DoorDemo.Door` / `DoorDemo.Button` are not in the **Add Component** list | The editor did not load `DoorDemo.dll`: build it (step 3), start `stok_editor.exe` from `C:\stokbrot-sdk\bin` and look for `game module DoorDemo` in Console > Log. After every rebuild restart the editor. |
| Build: `Could not find a package configuration file provided by "Stokbrot"` | `-DCMAKE_PREFIX_PATH` must be the SDK folder (the one that holds `lib\cmake\Stokbrot`). |
| The engine refuses the module (other build flavour) | Build the module in **Release** (`-DCMAKE_BUILD_TYPE=Release`) against a Release SDK. |
| Every object is a checkerboard cube | That is correct: it is the stand-in cube drawn when `model` is empty. Nothing visible at all: check `scale` is not 0 and press **F**. |
| Prompt never appears | The player entity is not called exactly `player`, or you are farther than `radius` (measured to the center of the button, including height), or the player started another scene. |
| Prompt box appears but without text | No font: put a `.ttf` in `ui\fonts\` and make `font-family` in `popup.rcss` its name. Console log category `ui` names failures. |
| Prompt appears but **E** does nothing | `config\input.json` has no `Interact` action; or `once` is ticked and the button was used (see `presses`); or `target` does not match the door's name (case sensitive). |
| WASD does nothing | `config\input.json` is missing, or `playerControlled` is not ticked on the player's CharacterController. |
| The door does not move | `DoorDemo.Door` is missing on the target, or the button's `event` is not `door.open`. |
| You walk through the door / get stuck | The door needs **Collider** and **RigidBody** with `kind` **Kinematic**. |
| The door jumps to a wrong height | `closedY` must equal the door's `position.y`. |
| I changed the C++ code | Rebuild (step 3), restart the editor; a running player picks up the new dll by itself (hot reload). |

## 18. Compare with the finished demo

In the repository, `build\dev\bin\stok_player.exe --project projects\fps_game --scene projects\fps_game\scenes\door_demo.scene`
runs the same door with the fps_game code (which adds a sound).

## Where the data lives

| What | Where (in your project folder) |
|---|---|
| your scene | `scenes\door.scene` |
| components and systems (C++) | `code\src\module.cpp` |
| hint and popup look | `ui\prompt.rml`, `ui\popup.rml`, `ui\popup.rcss` |
| key bindings (Interact = E) | `config\input.json` |
| the project file (start scene, module name) | `DoorDemo.stokproj` |
