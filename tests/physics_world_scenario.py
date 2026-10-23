#!/usr/bin/env python3
"""Scenario test of physics in the world (Task 9.1): Collider and RigidBody components in a scene file become bodies, the Physics stage steps them
with the fixed tick, and the game module sees raycasts and trigger events through the facade. Deterministic (--fixed-dt, headless, no GPU).

Scene: a static ground (top at y = 0), a dynamic crate dropped from y = 5 (rests at y = 0.5), a dynamic ball dropped through a trigger volume
(enterEvent "alarm.start": fps_game's alarm handler plays its sounds), a RayProbe at (5, 3, 0) shooting down (hits the ground 3 m below, event
"probe.hit"), and a crate that has a Collider but no RigidBody (static, never moves).

Usage: physics_world_scenario.py <stok_player.exe> <fps_game module (.dll)> <fps_game project folder>
"""
import json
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


BOX = {"shape": "Box", "halfExtents": [0.5, 0.5, 0.5]}
SCENE = {"format": "stok.scene", "version": 1, "entities": [
    entity(1, "ground", [0, -0.5, 0], Collider={"shape": "Box", "halfExtents": [20, 0.5, 20]}),
    entity(2, "crate", [0, 5, 0], Collider=BOX, RigidBody={"kind": "Dynamic"}),
    entity(3, "ball", [-5, 3, 0], Collider={"shape": "Sphere", "radius": 0.5}, RigidBody={"kind": "Dynamic"}),
    entity(4, "zone", [-5, 0.5, 0], Collider={"shape": "Box", "halfExtents": [1, 1, 1], "trigger": True, "enterEvent": "alarm.start"}),
    entity(5, "probe", [5, 3, 0], **{"fps_game.RayProbe": {"direction": [0, -1, 0], "maxDistance": 10.0, "event": "probe.hit"}}),
    entity(6, "wall_crate", [8, 0.5, 0], Collider=BOX),
]}


def components(saved, name):
    for e in json.loads(saved.read_text())["entities"]:
        if e["components"].get("Name", {}).get("value") == name:
            return e["components"]
    return {}


def run(tmp, tag, frames):
    project = tmp / f"project_{tag}"
    shutil.copytree(GAME_PROJECT, project, ignore=shutil.ignore_patterns("code", ".cache"))
    (project / "scenes").mkdir(exist_ok=True)
    (project / "scenes" / "level.scene").write_text(json.dumps(SCENE))
    saved, stats = tmp / f"{tag}.scene", tmp / f"{tag}.json"
    r = subprocess.run([str(tmp / "bin" / PLAYER.name), "--headless", "--project", str(project), "--user-dir", str(tmp / f"user_{tag}"),
                        "--scene", str(project / "scenes" / "level.scene"), "--frames", str(frames), "--fixed-dt", repr(TICK),
                        "--save-scene", str(saved), "--stats", str(stats)], capture_output=True, text=True, timeout=120)
    return r, saved, json.loads(stats.read_text()) if stats.exists() else {}


with tempfile.TemporaryDirectory(prefix="stok_physics_") as tmp:
    tmp = Path(tmp)
    (tmp / "bin").mkdir()
    for f in PLAYER.parent.glob("*.dll"):
        if f.name != MODULE.name:
            shutil.copy2(f, tmp / "bin" / f.name)
    shutil.copy2(PLAYER, tmp / "bin" / PLAYER.name)
    shutil.copy2(MODULE, tmp / "bin" / MODULE.name)

    r, saved, stats = run(tmp, "a", 240)  # 4 s
    out = r.stdout + r.stderr
    check("the player runs the scene with colliders", r.returncode == 0 and "game module fps_game" in out, out[-600:])
    c, run_values = stats.get("counters", {}), stats.get("run", {})

    crate = components(saved, "crate").get("Transform", {}).get("position", [0, 0, 0])
    check("the dropped crate rests on the ground (y = 0.5)", abs(crate[1] - 0.5) < 0.05 and abs(crate[0]) < 0.01 and abs(crate[2]) < 0.01, crate)
    ball = components(saved, "ball").get("Transform", {}).get("position", [0, 0, 0])
    check("the ball fell through the trigger and rests on the ground (y = 0.5)", abs(ball[1] - 0.5) < 0.05, ball)
    check("a collider without a RigidBody stays where it is",
          components(saved, "wall_crate").get("Transform", {}).get("position") == [8, 0.5, 0], components(saved, "wall_crate"))

    probe = components(saved, "probe").get("fps_game.RayProbe", {})
    check("the module's raycast hit the ground collider 3 m below",
          probe.get("done") is True and probe.get("hitName") == "ground" and abs(probe.get("hitDistance", 0) - 3.0) < 0.01
          and probe.get("hitSurface") == "default", probe)

    log = run_values.get("game.sound_log", "")
    sounds = [s.split("@") for s in log.split(",")] if log else []
    check("the trigger's enterEvent reached the module's handler (alarm sounds)",
          [s[0] for s in sounds] == ["alarm_siren", "door_motor", "alarm_siren"], log)
    check("... when the ball reached the volume (0.3 .. 0.8 s)", bool(sounds) and 0.3 <= float(sounds[0][1]) <= 0.8, log)

    check("stats: 5 bodies, one step per tick, one trigger event, bodies created = 5",
          c.get("physics.bodies") == 5 and c.get("physics.steps") == c.get("sim.ticks") and c.get("physics.runtime.triggerEvents") == 1
          and c.get("physics.runtime.bodiesCreated") == 5, {k: v for k, v in c.items() if k.startswith("physics") or k == "sim.ticks"})
    check("stats: the raycast went through the facade", c.get("game.raycasts", 0) >= 1 and c.get("physics.runtime.raycasts", 0) >= 1, c)
    check("no errors in the log", c.get("log.errors") == 0 and c.get("log.critical") == 0, c)

    # a second run gives bit-identical poses
    r2, saved2, _ = run(tmp, "b", 240)
    same = all(components(saved, n).get("Transform") == components(saved2, n).get("Transform") for n in ("crate", "ball"))
    check("a second run is bit-identical", r2.returncode == 0 and same, [components(saved, "crate").get("Transform"), components(saved2, "crate").get("Transform")])

if failures:
    print(f"{len(failures)} check(s) failed")
    sys.exit(1)
print("all physics world scenario checks passed")
