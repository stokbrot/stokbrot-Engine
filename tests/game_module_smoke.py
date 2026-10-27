#!/usr/bin/env python3
"""End-to-end test of game modules (Task 8.2): the player opens the project's module, a system of the module changes the loaded scene,
and a module that does not match is refused with a message while the player carries on.

Usage: game_module_smoke.py <stok_player.exe> <fps_game module (.dll/.so)> <stok_probe_module (.dll/.so), a library that is no game module>
"""
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

PLAYER, MODULE, NOT_A_MODULE = sys.argv[1], Path(sys.argv[2]), Path(sys.argv[3])
failures = []


def check(name, ok, detail=""):
    print(("PASS " if ok else "FAIL ") + name + ("" if ok else "\n     " + str(detail)))
    if not ok:
        failures.append(name)


SCENE = {"format": "stok.scene", "version": 1, "entities": [{"id": "00000000000000000000000000000001",
                       "components": {"Name": {"value": "Target"},
                                      "fps_game.Health": {"current": 250.0, "max": 100.0}}},
                      {"id": "00000000000000000000000000000002",
                       "components": {"Name": {"value": "Hurt"},
                                      "fps_game.Health": {"current": 90.0, "max": 80.0}}}]}


def health(path):
    entities = json.loads(path.read_text())["entities"]
    return {e["components"]["Name"]["value"]: e["components"]["fps_game.Health"]["current"] for e in entities}


with tempfile.TemporaryDirectory(prefix="stok_game_module_") as tmp:
    tmp = Path(tmp)
    # the player looks for <name>.dll next to its own executable: run a copy of the player folder's pieces is not needed, the real
    # module is already there. A second project names a module that does not exist and one that is not a module.
    def project(name, module):
        folder = tmp / name
        (folder / "scenes").mkdir(parents=True)
        (folder / f"{name}.stokproj").write_text(json.dumps({"name": name, "engineVersion": "0.2.0", "startScene": "scenes/main.scene",
                                                            "settings": {"gameModule": module}}))
        (folder / "scenes" / "main.scene").write_text(json.dumps(SCENE))
        return folder

    def play(folder, tag, frames="12", *extra):
        saved = tmp / f"{tag}.scene"
        stats = tmp / f"{tag}.json"
        r = subprocess.run([PLAYER, "--headless", "--project", str(folder), "--user-dir", str(tmp / f"user_{tag}"), "--fixed-dt", "0.016667",
                            "--frames", frames, "--scene", str(folder / "scenes" / "main.scene"), "--save-scene", str(saved), "--stats", str(stats), *extra],
                           capture_output=True, text=True, timeout=120)
        return r, saved, (json.loads(stats.read_text()) if stats.exists() else {})

    # the module that is built and installed: fps_game
    good = project("with_module", MODULE.stem)
    r, saved, stats = play(good, "good")
    check("the player runs with the module", r.returncode == 0, r.stdout[-500:] + r.stderr[-500:])
    counters = stats.get("counters", stats)
    flat = json.dumps(stats)
    module_counters = {k: v for k, v in counters.items() if k.startswith("game.module.")}
    check("stats: the module is loaded with 10 components and 12 systems", counters.get("game.module.loaded") == 1
          and counters.get("game.module.systems") == 12 and counters.get("game.module.components") == 10, str(module_counters))
    check("the module's system clamped the health (250 of 100 -> 100, 90 of 80 -> 80)", saved.exists() and health(saved) == {"Target": 100.0, "Hurt": 80.0},
          saved.read_text() if saved.exists() else "no saved scene")

    # no module named at all: the scene's unknown component is kept, nothing is clamped
    none = tmp / "no_module"
    shutil.copytree(good, none)
    proj = none / "with_module.stokproj"
    data = json.loads(proj.read_text())
    del data["settings"]["gameModule"]
    proj.write_text(json.dumps(data))
    r, saved, stats = play(none, "none")
    check("without gameModule the player runs and loads no module", r.returncode == 0 and '"game.module.loaded"' not in json.dumps(stats), r.stdout[-500:] + r.stderr[-500:])

    # a module that is not there
    missing = project("missing_module", "does_not_exist")
    r, saved, stats = play(missing, "missing")
    check("a missing module is refused with a message naming the file and the player carries on",
          r.returncode == 0 and "does_not_exist" in (r.stdout + r.stderr) and "game module refused" in (r.stdout + r.stderr), r.stdout[-500:] + r.stderr[-500:])
    check("stats: one module refused", '"game.module.refused": 1' in json.dumps(stats), json.dumps(stats)[-400:])

    # a library without the entry point: the probe DLL sits next to the player too
    wrong = project("not_a_module", NOT_A_MODULE.stem)
    r, saved, stats = play(wrong, "wrong")
    check("a library that is no game module is refused (no entry point) and the player carries on",
          r.returncode == 0 and "stokGetGameModule" in (r.stdout + r.stderr), r.stdout[-500:] + r.stderr[-500:])

if failures:
    print(f"{len(failures)} check(s) failed")
    sys.exit(1)
print("all game module checks passed")
