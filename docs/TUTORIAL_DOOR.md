# Tutorial: a door that opens when you press a button

You will build, in the editor and without writing any code, a small room with a **door** and a **button**. When
you walk up to the button a hint ("Press E to use") appears; press **E** and the door slides open (smooth start
and stop) while a text box ("Door opened") pops up for a few seconds.

![The finished demo: door half open, popup visible](tutorial/door_demo.png)

The finished result is the scene `projects/fps_game/scenes/door_demo.scene`. Build your own first, then open the
demo (step 14) to compare.

What you use, all of it already in the `fps_game` project:

| Piece | What it is |
|---|---|
| `fps_game.Door` | slides its entity up when opened; listens for the event `door.open` |
| `fps_game.Button` | shows a hint when the player is close; on **E** sends an event to another entity, plays a sound and shows a popup |
| `projects/fps_game/ui/prompt.rml`, `popup.rml`, `popup.rcss` | the hint and the popup text box (look and position) |

## 0. Before you start (read this once)

* Build the project once: `cmake --preset dev` and `cmake --build --preset dev` (from a Visual Studio 2022 developer
  shell). Everything you need lands in **`build\dev\bin`**: `stok_editor.exe`, `stok_player.exe` and **`fps_game.dll`**
  (the game code with the Door and Button components).
* **The editor loads `fps_game.dll` once, when a project opens.** If somebody changes the game code (C++), rebuild
  and **restart the editor**; it does not reload code while it runs. You do not need this for the tutorial itself,
  only if you change code later.
* The editor can edit and save the scene, but its **Play** button does not give the game its input, UI and sound
  (the editor runs the game systems without those services). **Test in `stok_player.exe`** (step 12).
* The editor has no "New scene" command: it always shows the project's **start scene**. Step 1 points the project
  at a scene file of your own. This changes `projects/fps_game/fps_game.stokproj`; step 14 shows how to undo it.

## 1. Open the project and start an empty scene

1. Run `build\dev\bin\stok_editor.exe`. In the project browser type the path of the project in the path box:
   `projects\fps_game\fps_game.stokproj` (or click it under **Recent projects**) and open it.
   *You see:* the Hierarchy full of entities (the start scene is the main menu).
2. Menu **File > Project Settings...**. Change **Start scene** to `scenes/my_door.scene`, click **Save**.
   *You see:* a green "Saved fps_game.stokproj" next to the buttons.
3. Menu **File > Close Project**, then open the project again (path box or **Recent projects**).
   *You see:* an empty Hierarchy ("The scene is empty.") and an empty viewport. The log (Console > Log) says it
   cannot show the start scene because the file does not exist yet: that is fine, **File > Save Scene** (Ctrl+S)
   creates it. Press **Ctrl+S** now once; the status bar says `Saved scenes/my_door.scene`.

## 2. The vocabulary of the editor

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
| `door` | 0, 1.5, -3 | 2, 3, 0.4 | MeshRenderer, Collider, RigidBody (kind Kinematic), fps_game.Door |
| `button` | 2, 1, -2.75 | 0.3, 0.3, 0.1 | MeshRenderer, fps_game.Button |
| `sun` | 0, 10, 0 | (default) | Light, rotation x = -45 |
| `player` | 0, 0, -1 | (default) | CharacterController, Health (optional) |
| `eye` | 0, 1.6, -1 | (default) | Camera, PlayerCamera |

## 3. The floor

1. In the Hierarchy click **+ Entity**. *You see:* `New Entity` in the list, selected.
2. Inspector, component **Name**, field **Name**: click in the text box, select the text, type `floor`.
   *You see:* the Hierarchy entry now says `floor`.
3. Component **Transform**: `position` = 0, -0.5, -2 and `scale` = 12, 1, 14. Leave the small **lock** checkbox next
   to `scale` unchecked, otherwise changing one number changes the other two.
4. **Add Component > MeshRenderer**. *You see:* a checkerboard slab appears in the viewport (use the right mouse
   button + W/A/S/D to fly, **F** frames the selected entity).
5. **Add Component > Collider**. Nothing visible changes.
6. **Ctrl+S**.

## 4. The two wall pieces

Make `wall_left` and `wall_right` the same way (there is no copy and paste in the editor): **+ Entity**, name,
Transform position and scale from the table, **Add Component > MeshRenderer**, **Add Component > Collider**.

*You see:* two walls with a 2 m wide gap between them (x from -1 to 1).

## 5. The door

1. **+ Entity**, name it `door`, position 0, 1.5, -3, scale 2, 3, 0.4.
2. **Add Component > MeshRenderer**, **Add Component > Collider**.
3. **Add Component > RigidBody**, then set `kind` to **Kinematic** (a door that moves, but is not pushed by
   physics). Without it the door would move but the collision would stay behind.
4. **Add Component > fps_game.Door** and set (hover a field to read its tooltip):
   * `closedY` = **1.5**: the door's height when shut. *The door's Transform.y is closedY plus how far it has opened, so
     it must equal the position y you typed.*
   * `openHeight` = 3 (meters it slides up), `speed` = 2 (meters per second).
   * leave `open` unchecked, `progress` at 0.
   *You see:* the gap in the wall is closed by the door.
5. Test it once without a button: tick the `open` checkbox. The door's `progress` is only updated while the
   game runs, so nothing moves in the editor; untick it again. (To see the door move, use step 12.)

## 6. The button

1. **+ Entity**, name `button`, position 2, 1, -2.75, scale 0.3, 0.3, 0.1.
2. **Add Component > MeshRenderer** (a small plate on the right wall, facing you).
3. **Add Component > fps_game.Button**. Fields (hover for tooltips):

   | Field | Value | Meaning |
   |---|---|---|
   | `radius` | **3** | how close the player must be (the default 2 is a bit short here) |
   | `event` | `door.open` | the message sent when pressed |
   | `target` | `door` | the entity that receives it: **the exact name of your door** |
   | `message` | `Door opened` | the popup text; change it to anything |
   | `prompt` | `Press E to use` | the hint shown while you are close |
   | `seconds` | 2.5 | how long the popup stays |
   | `once` | checked | works one time only; untick for a button you can press again |
   | `sound` | `door_motor` | sound played at the button; empty = silent |
   | `presses` | (greyed out) | the game counts uses here |

4. **Ctrl+S**.

## 7. Light

**+ Entity**, name `sun`, position 0, 10, 0. **Add Component > Light**: `kind` = **Directional**, `intensity` 3,
tick `castsShadows`. In **Transform** set `rotation` x = **-45** (y and z 0): the light points down at an angle.
*You see:* the scene lit with shadows. (Without a light everything is dark.)

## 8. The player

The game looks for an entity named `player` (the button measures distance to it) and a camera that follows it.

1. **+ Entity**, name `player`, position 0, 0, -1. This is where the player's **feet** are.
2. **Add Component > CharacterController** and tick **playerControlled** (the keyboard now moves it).
3. Optional: **Add Component > fps_game.Health** so the health bar of the HUD shows 100.
4. **+ Entity**, name `eye`, position 0, 1.6, -1. **Add Component > Camera** (fovY 1.2 is a good first person
   value, in radians) and **Add Component > PlayerCamera** (no settings needed).
5. **Ctrl+S**.

## 9. Something to look at behind the door (optional)

**+ Entity**, name `treasure`, position 0, 0.5, -6, **Add Component > MeshRenderer**. A cube behind the door.

## 10. Check the data

Your scene now has 9 entities. The file is **`projects/fps_game/scenes/my_door.scene`** (text, JSON; you may open it in
a text editor but do not edit it while the editor has unsaved changes). The Hierarchy should look like
`floor, wall_left, wall_right, door, button, sun, player, eye, treasure`.

## 11. How it works (two minutes)

* **Button** is a component of the game, shown by the editor because the game module registered it. Each tick the
  game looks at every entity with a Button. If the entity named `player` is closer than `radius` it shows the document
  `prompt` (file `projects/fps_game/ui/prompt.rml`) with your `prompt` text.
* When you press **E** (the input action *Interact*, defined in `projects/fps_game/config/input.json`; it is the
  same key for every game) the Button sends the event `door.open` to the entity called `target`, plays `sound` and shows the
  document `popup` (`projects/fps_game/ui/popup.rml`) with your `message`. A timer hides it after `seconds`.
* The game's **Door** system listens for `door.open`, sets `open` on that entity, and every tick slides the entity
  toward `closedY + openHeight`. The motion eases in and out (smoothstep) so it does not start or stop abruptly.
* Look and place of the hint and the popup: `projects/fps_game/ui/popup.rcss` (`#prompt_box`, `#popup_box`).
  Sounds: `projects/fps_game/sounds/sounds.json` (the sound event `door_motor` plays `weapon_change.ogg`).

## 12. Play it

Close nothing; the scene is saved. In a second terminal (the editor can stay open):

```
build\dev\bin\stok_player.exe --project projects\fps_game --scene projects\fps_game\scenes\my_door.scene
```

* **W A S D** to walk, mouse to look, **Esc** pauses (menu), then quit. Walk to the right until the plate on the wall
  is within 3 m. *You see:* the hint "Press E to use" in the lower middle of the screen.
* Press **E**. *You see:* the hint disappears, the text box "Door opened" appears at the top for 2.5 seconds, you hear
  the sound, and the door slides smoothly up. Walk through the gap.
* With `once` ticked, a second press does nothing and the hint does not come back.

## 13. Troubleshooting

| Problem | Cause and fix |
|---|---|
| `fps_game.Door` / `fps_game.Button` are not in the **Add Component** list | The editor did not load `fps_game.dll`: build it (`cmake --build --preset dev`), start `stok_editor.exe` from `build\dev\bin` and check Console > Log for `game module`. After every rebuild restart the editor. |
| Hierarchy empty and the viewport black after step 1 | Expected for a new file. Add entities, **Ctrl+S**. If the status bar says `Save failed`, the Start scene path is wrong (must be like `scenes/my_door.scene`, with forward slash). |
| Every object is a magenta/black checker | That is correct: it is the stand-in cube the engine draws when `model` is empty (see the screenshot above). Nothing visible at all: check `scale` is not 0 and the entity is in front of the camera (press **F**). |
| Prompt never appears | The player entity is not called exactly `player`, or you are farther than `radius` (distance is measured to the center of the button entity, including height), or the game was started with another scene. |
| Prompt appears but **E** does nothing | `once` is ticked and the button was already used (see `presses`); or `target` does not match the door's name (names are case sensitive); or the menu is open (Esc). |
| The door does not move | `fps_game.Door` is missing on the target; or the `event` field is not `door.open` (the Door only listens for that name). |
| The door moves but you walk through it / get stuck | Door needs **Collider** and **RigidBody** with `kind` **Kinematic**. |
| The door jumps to a wrong height | `closedY` must equal the door's `position.y`. |
| Door sinks into the floor when opened | `openHeight` is negative or the closedY is wrong; use positive values. |
| Popup text is missing | The files `ui/popup.rml`, `prompt.rml`, `popup.rcss` must exist in `projects/fps_game/ui`; Console log category `ui` names a failed document. |
| The editor Play button does nothing useful | Expected: the editor does not give the game input, UI and sound. Use `stok_player.exe` (step 12). |
| I changed the C++ code | Rebuild, restart the editor; the player picks up a rebuilt `fps_game.dll` by itself (hot reload). |

## 14. Compare with the demo, and undo the setup

* To see the finished demo: **File > Project Settings...**, Start scene = `scenes/door_demo.scene`, **Save**,
  **File > Close Project**, open the project again. Or just play it:
  `build\dev\bin\stok_player.exe --project projects\fps_game --scene projects\fps_game\scenes\door_demo.scene`.
* To get the normal game back: **File > Project Settings...**, Start scene = `scenes/main_menu.scene`, **Save**
  (or `git checkout projects/fps_game/fps_game.stokproj`).

## Where the data lives

| What | Where |
|---|---|
| your scene | `projects/fps_game/scenes/my_door.scene` |
| the demo scene | `projects/fps_game/scenes/door_demo.scene` |
| component definitions (C++) | `projects/fps_game/code/include/fps_game/components.hpp` (`Door`, `Button`) |
| their systems | `projects/fps_game/code/src/level.cpp` (`buttons`, `doors`) |
| popup and prompt look | `projects/fps_game/ui/popup.rml`, `prompt.rml`, `popup.rcss` |
| sounds | `projects/fps_game/sounds/sounds.json` |
| key bindings (Interact = E) | `projects/fps_game/config/input.json` |
| automatic test | `tests/button_scenario.py` (`ctest --preset dev -R button_scenario`) |
