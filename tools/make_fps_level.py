#!/usr/bin/env python3
"""Writes the fps_game level (Task 9.10): projects/fps_game/scenes/level.scene and main_menu.scene.

The level is a straight run of five 8 m wide rooms along -z built from the CC0 dungeon kit (4 m tiles and walls, assets/dungeon/*.glb), every
doorway on the lane x = +2:
  start room (z +2..-6) -> corridor with a checkpoint (-6..-14) -> alarm hall (-14..-22): the alarm panel, the trigger, the door at z = -22
  -> ambush room (-22..-30): four dormant enemies in two waves, crates -> exit corridor (-30..-34), exit door at z = -34 -> exit room (-34..-38).
Models are referenced by the GUIDs in the .meta files (run `stok_cooker scan --project projects/fps_game --fix` after adding assets).
main_menu.scene is the level plus an entity named "main_menu_marker": the game shows its main menu over it and Start closes the menu.
Usage: python tools/make_fps_level.py
"""
import json
import math
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1] / "projects" / "fps_game"
ASSETS = ROOT / "assets"
LANE = 2.0
Z_END = -38.0
counter = [0]


def guid_of(relative):
    meta = json.loads((ASSETS / (relative + ".meta")).read_text())
    return meta["guid"]


def quat_y(angle):
    return [0.0, math.sin(angle / 2), 0.0, math.cos(angle / 2)]


def entity(name, position, rotation=(0, 0, 0, 1), scale=(1, 1, 1), **components):
    counter[0] += 1
    comps = {"Name": {"value": name}, "Transform": {"position": list(position), "rotation": list(rotation), "scale": list(scale)}}
    comps.update(components)
    return {"id": f"{counter[0]:032x}", "components": comps}


def build():
    models = {n: guid_of(f"dungeon/{n}.glb") for n in ("floor_tile_large", "wall", "wall_arched", "pillar", "crates_stacked", "barrel_large", "torch_mounted")}
    minion = guid_of("characters/Skeleton_Minion.glb")
    out = []
    SAVED = {"Saved": {}}

    def mesh(name, model, position, rotation=(0, 0, 0, 1), scale=(1, 1, 1), **extra):
        out.append(entity(name, position, rotation, scale, MeshRenderer={"model": models[model]}, **extra))

    def box(name, position, half, surface="stone", **extra):
        out.append(entity(name, position, Collider={"shape": "Box", "halfExtents": list(half), "surface": surface}, **extra))

    # ground: one collider under everything, tiles on top of it
    box("floor", [0, -0.5, (2 + Z_END) / 2], [4.5, 0.5, (2 - Z_END) / 2 + 0.5], "stone")
    for row in range(10):
        for x in (-2.0, 2.0):
            mesh(f"tile_{row}_{int(x)}", "floor_tile_large", [x, 0, -4.0 * row])

    # side walls: 10 rows
    for row in range(10):
        z = -4.0 * row
        for side, x in (("w", -4.0), ("e", 4.0)):
            mesh(f"wall_{side}{row}", "wall", [x, 0, z], quat_y(math.pi / 2))
            box(f"wall_{side}{row}_c", [x, 2, z], [0.5, 2, 2])

    # cross walls at row boundaries: z = +2, -6, -14, -22, -30, -34, -38; (z, kind) kind: solid, doorway, door
    for zb, kind in ((2.0, "solid"), (-6.0, "doorway"), (-14.0, "doorway"), (-22.0, "door"), (-30.0, "doorway"), (-34.0, "exitdoor"), (Z_END, "solid")):
        mesh(f"cross_{int(zb)}_a", "wall", [-LANE, 0, zb])
        box(f"cross_{int(zb)}_a_c", [-LANE, 2, zb], [2, 2, 0.5])
        if kind == "solid":
            mesh(f"cross_{int(zb)}_b", "wall", [LANE, 0, zb])
            box(f"cross_{int(zb)}_b_c", [LANE, 2, zb], [2, 2, 0.5])
            continue
        mesh(f"cross_{int(zb)}_b", "wall_arched", [LANE, 0, zb])
        for dx in (-1.5, 1.5):  # the posts either side of the 2 m opening
            box(f"cross_{int(zb)}_post", [LANE + dx, 2, zb], [0.5, 2, 0.5])
        if kind in ("door", "exitdoor"):
            name = "door" if kind == "door" else "exit_door"
            # a stone slab 2 x 3 x 0.5 m; its origin is on the floor, so the collider (centered on the origin) covers y -1.5..1.5 and rises with the door
            out.append(entity(name, [LANE, 0, zb], scale=(0.5, 0.75, 0.5), MeshRenderer={"model": models["wall"]},
                              Collider={"shape": "Box", "halfExtents": [2, 2, 1], "surface": "stone"}, RigidBody={"kind": "Kinematic"},
                              **{"fps_game.Door": {"closedY": 0.0, "openHeight": 4.2, "speed": 2.0}}, **SAVED))

    # dressing
    for i, z in enumerate((-4.0, -12.0, -20.0, -28.0)):
        mesh(f"pillar_{i}", "pillar", [-3.0, 0, z])
        box(f"pillar_{i}_c", [-3.0, 2, z], [0.75, 2, 0.75])
    mesh("crates_a", "crates_stacked", [-2.6, 0, -24.5], quat_y(0.3))
    box("crates_a_c", [-2.6, 1.07, -24.5], [1.1, 1.07, 1.1], "wood")
    mesh("crates_b", "crates_stacked", [-2.4, 0, -28.2], quat_y(-0.2))
    box("crates_b_c", [-2.4, 1.07, -28.2], [1.1, 1.07, 1.1], "wood")
    mesh("barrel", "barrel_large", [3.0, 0, -9.5])
    box("barrel_c", [3.0, 1.0, -9.5], [0.9, 1.0, 0.9], "metal")
    for i, (x, z, yaw) in enumerate(((-3.45, -2.0, math.pi / 2), (3.45, -10.0, -math.pi / 2), (-3.45, -18.0, math.pi / 2), (3.45, -26.0, -math.pi / 2),
                                     (-3.45, -34.0, math.pi / 2))):
        mesh(f"torch_{i}", "torch_mounted", [x, 2.2, z], quat_y(yaw))
        out.append(entity(f"torch_light_{i}", [x * 0.8, 2.3, z], Light={"kind": "Point", "color": [1.0, 0.62, 0.3], "intensity": 30.0, "range": 11.0}))
    out.append(entity("sun", [0, 10, 0], quat_y(0.6), Light={"kind": "Directional", "color": [0.7, 0.75, 1.0], "intensity": 0.9, "castsShadows": False}))

    # the alarm
    out.append(entity("alarm_panel", [3.35, 1.4, -18.0]))
    out.append(entity("alarm_trigger", [LANE, 1.0, -17.0], **{"fps_game.Trigger": {"watch": "player", "radius": 2.5, "event": "alarm.start"}}, **SAVED))
    out.append(entity("checkpoint_1", [LANE, 1.0, -11.0], **{"fps_game.Trigger": {"watch": "player", "radius": 1.5, "event": "checkpoint"}}, **SAVED))
    out.append(entity("exit_trigger", [LANE, 1.0, -37.0], **{"fps_game.Trigger": {"watch": "player", "radius": 1.5, "event": "level.exit"}}, **SAVED))

    # the ambush: two waves of two (dormant until the objective system wakes them), facing the door
    for name, group, x, z in (("ambush_a1", "ambush_a", 1.0, -24.0), ("ambush_a2", "ambush_a", 3.0, -24.5),
                              ("ambush_b1", "ambush_b", 0.2, -28.0), ("ambush_b2", "ambush_b", 3.2, -28.6)):
        out.append(entity(name, [x, 0, z], [0, 1, 0, 0], MeshRenderer={"model": minion}, Animator={"controller": "enemy"}, CharacterController={},
                          NavAgent={"speed": 3.0},
                          **{"fps_game.Enemy": {"group": group, "dormant": True}, "fps_game.Health": {"current": 100.0, "max": 100.0}}, **SAVED))
    for i, (x, z) in enumerate(((-3.0, -26.5), (-3.0, -29.5), (3.2, -27.2))):
        out.append(entity(f"cover_{i}", [x, 0, z], **{"fps_game.CoverPoint": {}}))

    # the player: on the lane, facing -z, with a camera
    out.append(entity("player", [LANE, 0, 0.5], CharacterController={"playerControlled": True},
                      **{"fps_game.Weapon": {}, "fps_game.Health": {"current": 100.0, "max": 100.0}}, **SAVED))
    out.append(entity("eye", [LANE, 1.6, 0.5], Camera={"fovY": 1.2, "viewModelFovY": 0.7}, PlayerCamera={}))
    return out


def main():
    entities = build()
    scene = {"format": "stok.scene", "version": 1, "entities": entities}
    (ROOT / "scenes").mkdir(exist_ok=True)
    (ROOT / "scenes" / "level.scene").write_text(json.dumps(scene, indent=1) + "\n", newline="\n")
    counter[0] += 1
    menu = {"format": "stok.scene", "version": 1, "entities": entities + [entity("main_menu_marker", [0, 0, 0])]}
    (ROOT / "scenes" / "main_menu.scene").write_text(json.dumps(menu, indent=1) + "\n", newline="\n")
    print(f"wrote {len(entities)} entities")


if __name__ == "__main__":
    sys.exit(main())
