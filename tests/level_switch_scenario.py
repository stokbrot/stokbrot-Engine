#!/usr/bin/env python3
"""End-to-end test of level switching (decision 121): the player runs a project whose game module (tests/game/level_probe_module.cpp) calls
game::loadLevel, saves in level b, goes back to level a and loads the save, which must bring level b back with the progress it held.

Usage: level_switch_scenario.py <stok_player.exe> <level_probe module (.dll)>
"""
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

PLAYER, MODULE = (Path(a) for a in sys.argv[1:3])
failures = []


def check(name, ok, detail=""):
    print(("PASS " if ok else "FAIL ") + name + ("" if ok else "\n     " + str(detail)))
    if not ok:
        failures.append(name)


def scene(*names):
    return {"format": "stok.scene", "version": 1, "entities": [
        {"id": f"{i + 1:032x}", "components": {"Name": {"value": n}}} for i, n in enumerate(names)]}


with tempfile.TemporaryDirectory(prefix="stok_level_") as tmp:
    tmp = Path(tmp)
    bindir = tmp / "bin"
    bindir.mkdir()
    for f in PLAYER.parent.glob("*.dll"):
        if f.name != "fps_game.dll":
            shutil.copy2(f, bindir / f.name)
    player = bindir / PLAYER.name
    shutil.copy2(PLAYER, player)
    shutil.copy2(MODULE, bindir / "level_probe.dll")

    project = tmp / "proj"
    (project / "scenes").mkdir(parents=True)
    (project / "proj.stokproj").write_text(json.dumps({"name": "proj", "engineVersion": "0.2.0", "startScene": "scenes/a.scene",
                                                       "settings": {"gameModule": "level_probe"}}))
    (project / "scenes" / "a.scene").write_text(json.dumps(scene("room_a", "a_extra")))
    (project / "scenes" / "b.scene").write_text(json.dumps(scene("room_b")))

    def run(tag, frames):
        saved, stats = tmp / f"{tag}.scene", tmp / f"{tag}.json"
        r = subprocess.run([str(player), "--headless", "--project", str(project), "--user-dir", str(tmp / f"user_{tag}"),
                            "--scene", str(project / "scenes" / "a.scene"), "--frames", str(frames), "--fixed-dt", repr(1.0 / 60.0),
                            "--save-scene", str(saved), "--stats", str(stats)], capture_output=True, text=True, timeout=120)
        names = []
        if saved.exists():
            names = [e["components"].get("Name", {}).get("value") for e in json.loads(saved.read_text())["entities"]]
        return r, names, json.loads(stats.read_text()) if stats.exists() else {}

    r, names, stats = run("end", 60)
    check("exit code 0", r.returncode == 0, r.stdout + r.stderr)
    check("ends in level b with the loaded progress", sorted(n for n in names if n) == ["coins_7", "room_b"], names)
    check("nothing of level a is left", "room_a" not in names and "a_extra" not in names, names)
    check("three switches counted", stats.get("counters", stats).get("game.level_loads") == 3, stats.get("counters", stats).get("game.level_loads"))
    check("the run ends in b.scene", str(stats).count("scenes/b.scene") >= 1, str(stats)[:300])

    r, names, _ = run("early", 12)  # only the first switch has happened
    check("after the first switch only level b is there", [n for n in names if n] == ["room_b"], names)
    r, names, _ = run("before", 4)
    check("before the request level a is untouched", sorted(n for n in names if n) == ["a_extra", "room_a"], names)

print("level_switch_scenario:", "FAILED " + ", ".join(failures) if failures else "all passed")
sys.exit(1 if failures else 0)
