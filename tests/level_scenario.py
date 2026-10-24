#!/usr/bin/env python3
"""Scenario test of the fps_game level (Task 9.10): the real player with the fps_game module and the real level, scripted input only.

Run 1, the playthrough: the project's start scene (main_menu.scene) shows the main menu, a scripted click on Start begins the run, the player walks
down the lane, trips the checkpoint and the alarm, holds the trigger on the ambush (two waves of two enemies) and walks to the exit; the end screen
opens. Checked through the save slots the game writes: "start" (objective find_panel), "checkpoint" (written when the ambush is cleared: objective
exit, two checkpoints), "end" (objective done), and the saved scene (all four ambush enemies dead, the doors open, the player alive).
Run 2, death and retry: an enemy that kills with one shot; the player dies at the alarm, the death screen opens, a click on Retry loads the last
checkpoint: full health, the door closed, the ambush dormant again.
Numbers the test fixes in data files (no god mode): enemy damage and the magazine.

Usage: level_scenario.py <stok_player.exe> <stok_cooker.exe> <fps_game module (.dll)> <fps_game project folder>
"""
import json
import math
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

PLAYER, COOKER, MODULE, GAME_PROJECT = (Path(a) for a in sys.argv[1:5])
failures = []
TICK = 1.0 / 60.0
START_BUTTON = (640, 296)  # first button of the menu documents at 1280x720
ENEMY = {"damage": 0.5, "aimError": 0.04, "corpseSeconds": 500.0, "attackRange": 3.0}
SWEEP_PIXELS, SWEEP_STEPS = 3, 12  # a look sweep of 36 px each way
GUN = {"magazine": 100, "reserve": 1000, "spread": 0.0}


def check(name, ok, detail=""):
    print(("PASS " if ok else "FAIL ") + name + ("" if ok else "\n     " + str(detail)))
    if not ok:
        failures.append(name)


def click(frame, x, y):
    return [{"frame": frame, "type": "mouse_move", "dx": 0, "dy": 0, "x": x, "y": y},
            {"frame": frame + 2, "type": "mouse_down", "button": "Left"},
            {"frame": frame + 3, "type": "mouse_up", "button": "Left"}]


def sweep(first, last):
    """Mouse look back and forth while the trigger is held, so every enemy in the doorway crosses the line of fire (yaw, no pitch)"""
    out, direction, frame, i = [], 1, first, 0
    while frame < last:
        out.append({"frame": frame, "type": "mouse_move", "dx": direction * SWEEP_PIXELS, "dy": 0})
        i += 1
        if i % SWEEP_STEPS == 0:
            direction = -direction
        frame += 3
    return out


def key(down, up, name):
    return [{"frame": down, "type": "key_down", "key": name}, {"frame": up, "type": "key_up", "key": name}]


def components(scene, name):
    for e in json.loads(scene.read_text())["entities"]:
        if e["components"].get("Name", {}).get("value") == name:
            return e["components"]
    return {}


def enemies(scene):
    return [e["components"] for e in json.loads(scene.read_text())["entities"] if "fps_game.Enemy" in e["components"]]


with tempfile.TemporaryDirectory(prefix="stok_level_") as tmp:
    tmp = Path(tmp)
    (tmp / "bin").mkdir()
    for f in PLAYER.parent.glob("*.dll"):
        if f.name != MODULE.name:
            shutil.copy2(f, tmp / "bin" / f.name)
    for folder in ("engine_assets", "shaders"):
        if (PLAYER.parent / folder).is_dir():
            shutil.copytree(PLAYER.parent / folder, tmp / "bin" / folder)
    shutil.copy2(PLAYER, tmp / "bin" / PLAYER.name)
    shutil.copy2(MODULE, tmp / "bin" / MODULE.name)
    project = tmp / "project"
    shutil.copytree(GAME_PROJECT, project, ignore=shutil.ignore_patterns("code", ".cache"))
    cook = subprocess.run([str(COOKER), "cook", "--project", str(project)], capture_output=True, text=True, timeout=600)
    check("the level's assets cook", cook.returncode == 0, cook.stdout[-500:] + cook.stderr[-500:])
    enemy_data = json.loads((project / "data" / "enemy.json").read_text())
    (project / "data" / "enemy.json").write_text(json.dumps({**enemy_data, **ENEMY}))
    gun_data = json.loads((project / "data" / "weapon.json").read_text())
    (project / "data" / "weapon.json").write_text(json.dumps({**gun_data, **GUN}))

    def run(tag, frames, events, enemy=None):
        user = tmp / f"user_{tag}"
        if enemy:
            (project / "data" / "enemy.json").write_text(json.dumps({**enemy_data, **ENEMY, **enemy}))
        script = tmp / f"{tag}_input.json"
        script.write_text(json.dumps({"version": 1, "events": events}))
        saved, stats = tmp / f"{tag}.scene", tmp / f"{tag}.json"
        r = subprocess.run([str(tmp / "bin" / PLAYER.name), "--headless", "--headless-vulkan", "--project", str(project), "--user-dir", str(user),
                            "--frames", str(frames), "--fixed-dt", repr(TICK), "--input-script", str(script), "--save-scene", str(saved), "--stats", str(stats),
                            "--set", "render.width=1280", "--set", "render.height=720", "--set", "gpu.validation=true"],
                           capture_output=True, text=True, timeout=600)
        st = json.loads(stats.read_text()) if stats.exists() else {}
        return r, saved, st, user

    def slot(user, name):
        path = user / "saves" / f"{name}.save"
        return json.loads(path.read_text()) if path.exists() else None

    def clean(st):
        c = st.get("counters", {})
        return c.get("log.errors") == 0 and c.get("log.critical") == 0 and c.get("gpu.validation.errors") == 0

    # 1. the playthrough. walk 4 m/s: W from frame 20 reaches the alarm trigger (z = -14.5) at ~frame 230 and stops at ~z = -16; fire from frame 330 to
    # 1500 (the door opens 1 s after the alarm, wave 1 wakes 3 s after it, wave 2 after 8 s); walk on from frame 1700 to the exit trigger (z = -37)
    PLAY = 2300
    events = click(5, *START_BUTTON) + key(20, 262, "W") + [{"frame": 330, "type": "mouse_down", "button": "Left"}, {"frame": 1500, "type": "mouse_up", "button": "Left"}]
    events += sweep(340, 1500)
    events += key(1700, 2150, "W")
    r, saved, st, user = run("play", PLAY, events)
    out = r.stdout + r.stderr
    check("the playthrough exits 0", r.returncode == 0, out[-800:])
    check("no errors, zero validation errors", clean(st), {k: v for k, v in st.get("counters", {}).items() if "error" in k or "critical" in k})
    start, mid, end = slot(user, "start"), slot(user, "checkpoint"), slot(user, "end")
    check("Start from the menu wrote the start slot (objective find_panel)", bool(start) and start.get("progress", {}).get("objective") == "find_panel",
          start and start.get("progress"))
    check("clearing the ambush wrote a checkpoint (objective exit, both waves woken, two checkpoints)",
          bool(mid) and mid["progress"].get("objective") == "exit" and mid["progress"].get("waves_done") == "2" and mid["progress"].get("checkpoints") == "2",
          mid and mid.get("progress"))
    check("the exit wrote the end slot (objective done)", bool(end) and end["progress"].get("objective") == "done", end and end.get("progress"))
    foes = enemies(saved)
    check("all four ambush enemies are dead (state 5, not dormant)", len(foes) == 4 and all(e["fps_game.Enemy"].get("state") == 5 for e in foes),
          [e["fps_game.Enemy"].get("state") for e in foes])
    player = components(saved, "player")
    check("the player is alive and at the exit", player.get("fps_game.Health", {}).get("current", 0) > 0 and player["Transform"]["position"][2] < -35,
          [player.get("fps_game.Health"), player.get("Transform", {}).get("position")])
    check("both doors are open", all(components(saved, d).get("fps_game.Door", {}).get("open") for d in ("door", "exit_door")),
          [components(saved, d).get("fps_game.Door") for d in ("door", "exit_door")])
    c = st.get("counters", {})
    check("the click reached the menu (ui.events)", c.get("ui.events", 0) >= 1, c.get("ui.events"))

    # 2. death and retry: one shot kills; the player stands in the hall and does not fire; Retry at frame 1200 loads the checkpoint
    events = click(5, *START_BUTTON) + key(20, 262, "W") + click(1200, *START_BUTTON)
    r, saved, st, user = run("retry", 1260, events, enemy={"damage": 500.0})
    check("the retry run exits 0 and is clean", r.returncode == 0 and clean(st), (r.stdout + r.stderr)[-800:])
    player = components(saved, "player")
    health = player.get("fps_game.Health", {}).get("current")
    z = player.get("Transform", {}).get("position", [0, 0, 0])[2]
    check("after Retry the player has full health again, back at the corridor checkpoint", health == 100.0 and -12.5 < z < -8.0, [health, z])
    check("the door is closed again and the ambush is dormant again", components(saved, "door").get("fps_game.Door", {}).get("open") is False
          and all(e["fps_game.Enemy"].get("dormant") for e in enemies(saved)), [components(saved, "door").get("fps_game.Door"), [e["fps_game.Enemy"] for e in enemies(saved)]])

print(f"{len(failures)} failure(s)")
sys.exit(1 if failures else 0)
