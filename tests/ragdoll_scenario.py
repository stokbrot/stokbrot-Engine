#!/usr/bin/env python3
"""Scenario test of ragdolls in the player (Task 13.4, decision 133): an fps_game enemy with a skinned model and an Animator dies (Health 0), the
module calls game::ragdoll, the animation runtime builds capsule bodies from the skeleton in the physics world and copies the simulated pose to
the skin. Headless with a Vulkan device (--headless-vulkan: the model is loaded), deterministic with --fixed-dt. A second run is identical.

Usage: ragdoll_scenario.py <stok_player.exe> <stok_cooker.exe> <fps_game module (.dll)> <fps_game project folder> <test_assets folder>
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


CONTROLLER = {"layers": [{"name": "base", "initial": "bend", "states": [{"name": "bend", "clip": "bend"}]}]}

with tempfile.TemporaryDirectory(prefix="stok_ragdoll_scn_") as tmp:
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

    def run(tag, frames, health):
        project = tmp / f"project_{tag}"
        shutil.copytree(GAME_PROJECT, project, ignore=shutil.ignore_patterns("code", ".cache", "characters", "dungeon"))
        (project / "assets" / "models").mkdir(parents=True, exist_ok=True)
        shutil.copy2(TEST_ASSETS / "models" / "skinned_arm.glb", project / "assets" / "models" / "skinned_arm.glb")
        (project / "anim").mkdir(exist_ok=True)
        (project / "anim" / "arm.json").write_text(json.dumps(CONTROLLER))
        scan = subprocess.run([str(COOKER), "scan", "--project", str(project), "--fix"], capture_output=True, text=True, timeout=120)
        assert scan.returncode == 0, scan.stderr
        guid = next(a["guid"] for a in json.loads(scan.stdout)["assets"] if a["path"].endswith("skinned_arm.glb"))
        cook = subprocess.run([str(COOKER), "cook", "--project", str(project)], capture_output=True, text=True, timeout=300)
        assert cook.returncode == 0, cook.stdout[-500:] + cook.stderr[-500:]
        world = {"format": "stok.scene", "version": 1, "entities": [
            entity(1, "ground", [0, -0.5, 0], Collider={"shape": "Box", "halfExtents": [20, 0.5, 20], "surface": "dirt"}),
            entity(2, "enemy", [0, 1.0, -3], MeshRenderer={"model": guid}, Animator={"controller": "arm"},
                   **{"fps_game.Enemy": {}, "fps_game.Health": {"current": health, "max": 100.0}}),
            entity(3, "eye", [0, 1.0, 6], Camera={"fovY": 1.0}),
        ]}
        (project / "scenes").mkdir(exist_ok=True)
        (project / "scenes" / "level.scene").write_text(json.dumps(world))
        stats = tmp / f"{tag}.json"
        r = subprocess.run([str(tmp / "bin" / PLAYER.name), "--headless", "--headless-vulkan", "--project", str(project), "--user-dir", str(tmp / f"user_{tag}"),
                            "--scene", str(project / "scenes" / "level.scene"), "--frames", str(frames), "--fixed-dt", repr(TICK),
                            "--stats", str(stats)], capture_output=True, text=True, timeout=180)
        return r, json.loads(stats.read_text()) if stats.exists() else {}

    r, st = run("dead", 150, 0.0)
    c = st.get("counters", {})
    check("the player runs the scene", r.returncode == 0, (r.stdout + r.stderr)[-600:])
    check("a dead skinned enemy has exactly one ragdoll", c.get("physics.ragdolls") == 1 and c.get("anim.ragdoll.created") == 1 and c.get("anim.ragdoll.failed") == 0,
          {k: v for k, v in c.items() if "ragdoll" in k})
    check("its bodies are counted", c.get("physics.ragdoll_bodies", 0) >= 1, c.get("physics.ragdoll_bodies"))
    check("the skin came from the simulation", c.get("anim.ragdoll.poses", 0) > 0, c.get("anim.ragdoll.poses"))
    check("no errors in the log", c.get("log.errors") == 0 and c.get("log.critical") == 0, (c.get("log.errors"), c.get("log.critical")))
    check("no Vulkan validation errors", c.get("gpu.validation.errors", 0) == 0, c.get("gpu.validation.errors"))

    r2, st2 = run("dead2", 150, 0.0)
    c2 = st2.get("counters", {})
    check("a second run gives the same ragdoll counters", {k: v for k, v in c2.items() if "ragdoll" in k and k != "anim.ragdoll.poses"} ==
          {k: v for k, v in c.items() if "ragdoll" in k and k != "anim.ragdoll.poses"}, (c2, c))

    r3, st3 = run("alive", 60, 100.0)
    c3 = st3.get("counters", {})
    check("a living enemy has no ragdoll", r3.returncode == 0 and c3.get("physics.ragdolls") == 0 and c3.get("anim.ragdoll.created", 0) == 0,
          {k: v for k, v in c3.items() if "ragdoll" in k})

if failures:
    print(f"{len(failures)} check(s) failed")
    sys.exit(1)
print("all ragdoll scenario checks passed")
