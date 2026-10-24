#!/usr/bin/env python3
"""The fps_game HUD (Task 9.5): the headless player renders project://ui/hud.rml at 320x180 with known values and compares the screenshot with a
golden. A second run with other values in project://data/hud.json (set by the game module through the facade) must show different pixels.

Usage: hud_golden.py <stok_player.exe> <stok_golden_compare.exe> <fps_game project> <golden folder> <work folder> [--update]
"""
import json
import shutil
import subprocess
import sys
from pathlib import Path

PLAYER, COMPARE = sys.argv[1], sys.argv[2]
PROJECT, GOLDEN_DIR, WORK = Path(sys.argv[3]), Path(sys.argv[4]), Path(sys.argv[5])
UPDATE = "--update" in sys.argv
SIZE = (320, 180)
failures = []


def check(name, condition, detail=""):
    print(f"{'PASS' if condition else 'FAIL'}: {name}" + (f"  ({detail})" if detail and not condition else ""))
    if not condition:
        failures.append(name)


if WORK.exists():
    shutil.rmtree(WORK)
project = WORK / "project"
shutil.copytree(PROJECT, project, ignore=shutil.ignore_patterns(".cache", "code"))

(WORK / "empty.scene").write_text(json.dumps({"format": "stok.scene", "version": 1, "entities": []}))  # the goldens show the UI over an empty world, not the level (Task 9.10)
SHOTS = [
    ("hud_default", {"objective": "Find the exit", "ammo": "-- / --"}),
    ("hud_changed", {"objective": "Reach the roof", "ammo": "12 / 30"}),
]
shots = {}
for name, values in SHOTS:
    (project / "data" / "hud.json").write_text(json.dumps({"$type": "fps_game.HudText", **values}))
    shot, stats_path = WORK / f"{name}.png", WORK / f"{name}.json"
    run = subprocess.run(
        [PLAYER, "--headless", "--headless-vulkan", "--user-dir", str(WORK / "user"), "--project", str(project), "--scene", str(WORK / "empty.scene"), "--frames", "5", "--fixed-dt", repr(1.0 / 60.0),
         "--screenshot", str(shot), "--stats", str(stats_path), "--set", "gpu.validation=true", "--set", f"render.width={SIZE[0]}",
         "--set", f"render.height={SIZE[1]}", "--set", "ui.scale=0.5"],
        capture_output=True, text=True, timeout=120)
    check(f"{name}: player exits 0", run.returncode == 0, f"exit {run.returncode}: {(run.stdout + run.stderr)[-600:]}")
    c = json.loads(stats_path.read_text()).get("counters", {}) if stats_path.exists() else {}
    check(f"{name}: one document shown, drawn, nothing failed", c.get("ui.documents") == 1 and c.get("ui.shown") == 1 and c.get("ui.draws", 0) > 0 and
          c.get("ui.failures") == 0 and c.get("ui.missingElements") == 0, {k: v for k, v in c.items() if k.startswith("ui.")})
    check(f"{name}: the module set values through the facade", c.get("game.ui_calls", 0) > 0, c.get("game.ui_calls"))
    check(f"{name}: the ui_rml pass was timed", "gpu.pass.ui_rml.us" in c, "")
    check(f"{name}: zero validation errors and warnings", c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0,
          (c.get("gpu.validation.errors"), c.get("gpu.validation.warnings")))
    shots[name] = shot
    golden = GOLDEN_DIR / f"{name}_{SIZE[0]}x{SIZE[1]}.png"
    if UPDATE:
        shutil.copyfile(shot, golden)
        print(f"updated {golden}")
        continue
    result = subprocess.run([COMPARE, str(shot), str(golden), "--tolerance", "10", "--max-diff-fraction", "0.002", "--diff", str(WORK / f"{name}_diff.png")],
                            capture_output=True, text=True, timeout=60)
    check(f"{name}: matches the golden image", result.returncode == 0, result.stdout + result.stderr)

if not UPDATE:
    differ = subprocess.run([COMPARE, str(shots["hud_default"]), str(shots["hud_changed"]), "--tolerance", "10", "--max-diff-fraction", "0.0001"],
                            capture_output=True, text=True, timeout=60)
    check("changing the values from the game changes the pixels (the compare of default against changed must FAIL)", differ.returncode != 0, differ.stdout)

print(f"{len(failures)} failure(s)")
sys.exit(1 if failures else 0)
