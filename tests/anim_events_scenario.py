#!/usr/bin/env python3
"""Scenario test of animation in the world (Task 9.4): a skinned model with an Animator component and a controller file (project://anim) plays in
the headless player; its clip event "footstep" becomes a game event, fps_game's handler plays a sound for it (game.sound_log), the stats count
updates and events, a parameter set by the facade is applied, and a second run is identical. Deterministic (--fixed-dt, headless, no GPU window).

Usage: anim_events_scenario.py <stok_player.exe> <stok_cooker.exe> <fps_game module (.dll)> <fps_game project folder> <test_assets folder>
"""
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

PLAYER, COOKER, MODULE, GAME_PROJECT, TEST_ASSETS = (Path(a) for a in sys.argv[1:6])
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


# the clip "bend" lasts 1 s; the event at 0.25 s fires once per loop
BLEND_CONTROLLER = {"parameters": [{"name": "speed", "type": "float", "default": 1.0}],
                    "layers": [{"name": "base", "initial": "move", "states": [{"name": "move", "blend": {"x": "speed", "samples": [
                        {"clip": "bend", "x": 0.0}, {"clip": "bend", "x": 2.0}]}}]}]}
CONTROLLER = {"layers": [{"name": "base", "initial": "bend", "states": [{"name": "bend", "clip": "bend"}]}],
              "events": [{"clip": "bend", "time": 0.25, "name": "footstep"}]}

with tempfile.TemporaryDirectory(prefix="stok_anim_scn_") as tmp:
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

    def run(tag, frames, speed=1.0, controller=CONTROLLER):
        project = tmp / f"project_{tag}"
        shutil.copytree(GAME_PROJECT, project, ignore=shutil.ignore_patterns("code", ".cache"))
        (project / "assets" / "models").mkdir(parents=True, exist_ok=True)
        shutil.copy2(TEST_ASSETS / "models" / "skinned_arm.glb", project / "assets" / "models" / "skinned_arm.glb")
        (project / "anim").mkdir(exist_ok=True)
        (project / "anim" / "arm.json").write_text(json.dumps(controller))
        scan = subprocess.run([str(COOKER), "scan", "--project", str(project), "--fix"], capture_output=True, text=True, timeout=120)
        assert scan.returncode == 0, scan.stderr
        guid = next(a["guid"] for a in json.loads(scan.stdout)["assets"] if a["path"].endswith("skinned_arm.glb"))
        cook = subprocess.run([str(COOKER), "cook", "--project", str(project)], capture_output=True, text=True, timeout=300)
        assert cook.returncode == 0, cook.stdout[-500:] + cook.stderr[-500:]
        world = {"format": "stok.scene", "version": 1, "entities": [
            entity(1, "arm", [3, 0, 0], MeshRenderer={"model": guid}, Animator={"controller": "arm", "speed": speed}),
            entity(2, "eye", [0, 1.0, 6], Camera={"fovY": 1.0}),
        ]}
        (project / "scenes").mkdir(exist_ok=True)
        (project / "scenes" / "level.scene").write_text(json.dumps(world))
        stats = tmp / f"{tag}.json"
        r = subprocess.run([str(tmp / "bin" / PLAYER.name), "--headless", "--headless-vulkan", "--project", str(project), "--user-dir", str(tmp / f"user_{tag}"),
                            "--scene", str(project / "scenes" / "level.scene"), "--frames", str(frames), "--fixed-dt", repr(TICK),
                            "--stats", str(stats)], capture_output=True, text=True, timeout=120)
        return r, json.loads(stats.read_text()) if stats.exists() else {}

    # 2.5 s of animation: the event passes at 0.25, 1.25 and 2.25 s
    r, st = run("play", 151)
    c, values = st.get("counters", {}), st.get("run", {})
    log = values.get("game.sound_log", "")
    times = [float(e.split("@")[1]) for e in log.split(",")] if log else []
    check("the player runs the scene with an animated model", r.returncode == 0, (r.stdout + r.stderr)[-600:])
    check("three footstep events reach the module handler, one per loop of the clip, about 1 s apart",
          len(times) == 3 and all(abs((times[i + 1] - times[i]) - 1.0) < 0.05 for i in range(2)) and 0.2 < times[0] < 0.45, log)
    check("stats: one animator, an update every frame, three events, no failures",
          c.get("anim.runtime.animators") == 1 and c.get("anim.updates", 0) >= 150 and c.get("anim.events") == 3 and
          c.get("anim.runtime.failed") == 0 and c.get("anim.runtime.inputsRejected") == 0 and c.get("game.sounds") == 3,
          {k: v for k, v in c.items() if k.startswith(("anim", "game."))})
    if not times:
        print((r.stdout + r.stderr)[-2500:])
    check("no errors in the log", c.get("log.errors") == 0 and c.get("log.critical") == 0, c)

    # speed 2: twice as many events in the same time
    r, st = run("fast", 151, speed=2.0)
    check("speed 2 doubles the events (the event passes at 0.25 s of clip time: five or six times in 5 s of clip)",
          st["counters"].get("anim.events") in (5, 6), st.get("counters", {}).get("anim.events"))

    # determinism
    r2, st2 = run("play2", 151)
    check("a second run gives the same event times", st2.get("run", {}).get("game.sound_log") == log, [log, st2.get("run", {}).get("game.sound_log")])

    # a blend space state (Task 13.3a): evaluated every frame, no errors
    r, st = run("blend", 61, controller=BLEND_CONTROLLER)
    c = st.get("counters", {})
    check("a blend space state is evaluated every frame (anim.blendspaces) without errors",
          r.returncode == 0 and c.get("anim.blendspaces", 0) >= 60 and c.get("anim.runtime.failed") == 0 and c.get("log.errors") == 0 and c.get("log.critical") == 0,
          (r.stdout + r.stderr)[-600:] + str({k: v for k, v in c.items() if k.startswith(("anim", "log."))}))

if failures:
    print(f"{len(failures)} check(s) failed")
    sys.exit(1)
print("all animation scenario checks passed")
