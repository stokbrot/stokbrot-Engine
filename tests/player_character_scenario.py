#!/usr/bin/env python3
"""Scenario test of the player character and camera (Task 9.2): the project's input map (config/input.json) turns scripted keys and mouse motion
into actions, a CharacterController entity walks, strafes, jumps onto a step and crouches under a ledge, a PlayerCamera follows it with mouse
look, and the camera.fov cvar changes the render camera but not the view-model FOV. Deterministic (--fixed-dt, headless, no GPU): the state is
read from the saved scene.

Every run is its own player process with a scripted route; frames are ticks (60 Hz).

Usage: player_character_scenario.py <stok_player.exe> <fps_game module (.dll)> <fps_game project folder>
"""
import json
import math
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

PLAYER, MODULE, GAME_PROJECT = (Path(a) for a in sys.argv[1:4])
failures = []
TICK = 1.0 / 60.0


def check(name, ok, detail=""):
    print(("PASS " if ok else "FAIL ") + name + ("" if ok else "\n     " + str(detail)))
    if not ok:
        failures.append(name)


def entity(n, name, position, **components):
    comps = {"Name": {"value": name}, "Transform": {"position": position, "rotation": [0, 0, 0, 1], "scale": [1, 1, 1]}}
    comps.update(components)
    return {"id": f"{n:032x}", "components": comps}


def box(n, name, center, half):
    return entity(n, name, center, Collider={"shape": "Box", "halfExtents": half})


def scene(player_at, extra):
    return {"format": "stok.scene", "version": 1, "entities": [
        box(1, "ground", [0, -0.5, 0], [30, 0.5, 40]),
        entity(2, "player", player_at, CharacterController={"playerControlled": True}),
        entity(3, "eye", [0, 1.6, 0], Camera={"fovY": 1.0, "viewModelFovY": 0.7}, PlayerCamera={}),
    ] + extra}


def keys(*spans):
    """spans: (key, first_frame, last_frame) -> key_down at first, key_up at last."""
    events = []
    for key, first, last in spans:
        events.append({"frame": first, "type": "key_down", "key": key})
        events.append({"frame": last, "type": "key_up", "key": key})
    return events


def components(saved, name):
    for e in json.loads(saved.read_text())["entities"]:
        if e["components"].get("Name", {}).get("value") == name:
            return e["components"]
    return {}


def pos(saved, name):
    return components(saved, name).get("Transform", {}).get("position", [0, 0, 0])


def yaw_of(q):  # q = [x, y, z, w]; forward = q * (0,0,-1)
    x, y, z, w = q
    fx = -2 * (x * z + w * y)
    fz = -(1 - 2 * (x * x + y * y))
    return math.atan2(-fx, -fz)


def pitch_of(q):
    x, y, z, w = q
    fy = 2 * (y * z - w * x) * -1
    return math.asin(max(-1.0, min(1.0, fy)))


with tempfile.TemporaryDirectory(prefix="stok_player_char_") as tmp:
    tmp = Path(tmp)
    (tmp / "bin").mkdir()
    for f in PLAYER.parent.glob("*.dll"):
        if f.name != MODULE.name:
            shutil.copy2(f, tmp / "bin" / f.name)
    shutil.copy2(PLAYER, tmp / "bin" / PLAYER.name)
    shutil.copy2(MODULE, tmp / "bin" / MODULE.name)

    def run(tag, world, events, frames, *extra):
        project = tmp / f"project_{tag}"
        shutil.copytree(GAME_PROJECT, project, ignore=shutil.ignore_patterns("code", ".cache"))
        (project / "scenes").mkdir(exist_ok=True)
        (project / "scenes" / "level.scene").write_text(json.dumps(world))
        script = tmp / f"{tag}_input.json"
        script.write_text(json.dumps({"version": 1, "events": events}))
        saved, stats = tmp / f"{tag}.scene", tmp / f"{tag}.json"
        r = subprocess.run([str(tmp / "bin" / PLAYER.name), "--headless", "--project", str(project), "--user-dir", str(tmp / f"user_{tag}"),
                            "--scene", str(project / "scenes" / "level.scene"), "--frames", str(frames), "--fixed-dt", repr(TICK),
                            "--input-script", str(script), "--save-scene", str(saved), "--stats", str(stats), *extra],
                           capture_output=True, text=True, timeout=120)
        return r, saved, json.loads(stats.read_text()) if stats.exists() else {}

    # 1. walk forward (W, 1 s at 4 m/s = -z) then strafe right (D, 0.5 s = +x)
    r, saved, stats = run("walk", scene([0, 0, 0], []), keys(("W", 0, 60), ("D", 60, 90)), 91)
    out = r.stdout + r.stderr
    check("the player runs the scene with a character and an input map", r.returncode == 0 and "input map:" not in out, out[-600:])
    p = pos(saved, "player")
    check("W walks forward (-z) 4 m in a second, D strafes right (+x) 2 m in half a second",
          abs(p[2] + 4.0) < 0.3 and abs(p[0] - 2.0) < 0.3 and abs(p[1]) < 0.02, p)
    c = stats.get("counters", {})
    check("stats: one character, moves driven by actions, camera updated every frame",
          c.get("player.characters") == 1 and c.get("player.moveUpdates", 0) >= 90 and c.get("player.cameraUpdates", 0) >= 90
          and c.get("input.actionUpdates", 0) >= 90, {k: v for k, v in c.items() if k.startswith(("player", "input.action", "camera"))})
    eye = pos(saved, "eye")
    check("the camera follows the eyes (1.6 m above the feet)", abs(eye[0] - p[0]) < 0.02 and abs(eye[2] - p[2]) < 0.02 and abs(eye[1] - 1.6) < 0.02, [eye, p])
    check("no errors in the log", c.get("log.errors") == 0 and c.get("log.critical") == 0, c)

    # 2. a step 0.8 m high: blocked without a jump, climbed with one
    step = [box(4, "step", [0, 0.4, -18], [5, 0.4, 12])]  # top at y 0.8, front at z = -6
    r, saved, _ = run("nostep", scene([0, 0, -3], step), keys(("W", 0, 150)), 151)
    p = pos(saved, "player")
    check("a 0.8 m step stops the walking character", r.returncode == 0 and abs(p[1]) < 0.05 and -6.0 < p[2] < -5.5, p)
    r, saved, _ = run("jump", scene([0, 0, -3], step), keys(("W", 0, 150)) + keys(("Space", 15, 20)), 151)
    p = pos(saved, "player")
    check("a jump gets onto the step (feet at 0.8) and the walk goes on over it", r.returncode == 0 and abs(p[1] - 0.8) < 0.05 and p[2] < -7.0, p)

    # 3. a ledge with 1.4 m clearance: standing (1.8 m) is stopped, crouching (1.0 m) passes
    ledge = [box(5, "ledge", [0, 1.9, -7], [5, 0.5, 1])]  # bottom at y 1.4, z from -8 to -6
    r, saved, _ = run("standing", scene([0, 0, -3], ledge), keys(("W", 0, 230)), 231)
    p = pos(saved, "player")
    check("a standing character is stopped by the ledge", r.returncode == 0 and p[2] > -6.0, p)
    r, saved, stats = run("crouching", scene([0, 0, -3], ledge), keys(("W", 0, 230), ("LeftCtrl", 0, 230)), 231)
    p = pos(saved, "player")
    check("a crouching character walks under it (slower: 2 m/s)", r.returncode == 0 and p[2] < -8.3 and abs(p[1]) < 0.02, p)

    # 4. mouse look: 524 counts right turn 90 degrees right, 50 counts up look 0.15 rad up; W then walks along the new heading (+x)
    events = [{"frame": 0, "type": "mouse_move", "dx": 524, "dy": -50}] + keys(("W", 5, 65))
    r, saved, _ = run("look", scene([0, 0, 0], []), events, 66)
    q = components(saved, "eye").get("Transform", {}).get("rotation", [0, 0, 0, 1])
    p = pos(saved, "player")
    check("the mouse turns the camera right by 524 * 0.003 rad and up by 50 * 0.003 rad",
          abs(yaw_of(q) + 524 * 0.003) < 0.01 and abs(pitch_of(q) - 0.15) < 0.01, [yaw_of(q), pitch_of(q), q])
    check("the character faces the camera's yaw and walks that way (+x after a right turn)", p[0] > 3.0 and abs(p[2]) < 0.4, p)
    r, saved, _ = run("sensitivity", scene([0, 0, 0], []), [{"frame": 0, "type": "mouse_move", "dx": 100, "dy": 0}], 3,
                      "--set", "input.mouse_sensitivity=2")
    q = components(saved, "eye").get("Transform", {}).get("rotation", [0, 0, 0, 1])
    check("input.mouse_sensitivity scales the look (2x)", abs(yaw_of(q) + 0.6) < 0.01, yaw_of(q))
    r, saved, _ = run("invert", scene([0, 0, 0], []), [{"frame": 0, "type": "mouse_move", "dx": 0, "dy": -100}], 3, "--set", "input.invert_y=true")
    q = components(saved, "eye").get("Transform", {}).get("rotation", [0, 0, 0, 1])
    check("input.invert_y flips the pitch", abs(pitch_of(q) + 0.3) < 0.01, pitch_of(q))

    # 5. camera.fov changes the render camera, the view model keeps its FOV
    r, saved, _ = run("fov", scene([0, 0, 0], []), [], 3, "--set", "camera.fov=90")
    cam = components(saved, "eye").get("Camera", {})
    check("camera.fov = 90 sets the camera's fovY (pi/2) and leaves viewModelFovY (0.7) alone",
          abs(cam.get("fovY", 0) - math.pi / 2) < 1e-3 and abs(cam.get("viewModelFovY", 0) - 0.7) < 1e-6, cam)
    r, saved, _ = run("fovdefault", scene([0, 0, 0], []), [], 3)
    cam = components(saved, "eye").get("Camera", {})
    check("the default camera.fov is 75 degrees", abs(cam.get("fovY", 0) - math.radians(75)) < 1e-3, cam)

    # 6. determinism: a second run is bit-identical
    r1, saved1, _ = run("det1", scene([0, 0, 0], step), keys(("W", 0, 60), ("Space", 15, 20)), 61)
    r2, saved2, _ = run("det2", scene([0, 0, 0], step), keys(("W", 0, 60), ("Space", 15, 20)), 61)
    same = all(components(saved1, n).get("Transform") == components(saved2, n).get("Transform") for n in ("player", "eye"))
    check("a second run is bit-identical", r1.returncode == 0 and r2.returncode == 0 and same,
          [components(saved1, "player").get("Transform"), components(saved2, "player").get("Transform")])

if failures:
    print(f"{len(failures)} check(s) failed")
    sys.exit(1)
print("all player character scenario checks passed")
