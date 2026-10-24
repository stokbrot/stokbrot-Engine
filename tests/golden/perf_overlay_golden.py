#!/usr/bin/env python3
"""The performance overlay (Task 10.0): the headless player draws perf.overlay with perf.overlay_freeze (fixed synthetic numbers) over the
cube test scene at 320x180 and compares the screenshot with a golden. A run without the overlay must differ.

Usage: perf_overlay_golden.py <stok_player.exe> <stok_golden_compare.exe> <golden folder> <work folder> [--update]
"""
import json
import shutil
import subprocess
import sys
from pathlib import Path

PLAYER, COMPARE = sys.argv[1], sys.argv[2]
GOLDEN_DIR, WORK = Path(sys.argv[3]), Path(sys.argv[4])
UPDATE = "--update" in sys.argv
SIZE = (320, 180)
failures = []


def check(name, condition, detail=""):
    print(f"{'PASS' if condition else 'FAIL'}: {name}" + (f"  ({detail})" if detail and not condition else ""))
    if not condition:
        failures.append(name)


if WORK.exists():
    shutil.rmtree(WORK)
WORK.mkdir(parents=True)


def run(name, extra):
    shot, stats_path = WORK / f"{name}.png", WORK / f"{name}.json"
    result = subprocess.run(
        [PLAYER, "--headless", "--headless-vulkan", "--user-dir", str(WORK / "user"), "--frames", "5", "--fixed-dt", repr(1.0 / 60.0),
         "--screenshot", str(shot), "--stats", str(stats_path), "--set", "gpu.validation=true", "--set", f"render.width={SIZE[0]}",
         "--set", f"render.height={SIZE[1]}", "--set", "render.test_scene=spheres"] + extra,
        capture_output=True, text=True, timeout=120)
    check(f"{name}: player exits 0", result.returncode == 0, f"exit {result.returncode}: {(result.stdout + result.stderr)[-600:]}")
    c = json.loads(stats_path.read_text()).get("counters", {}) if stats_path.exists() else {}
    check(f"{name}: zero validation errors and warnings", c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0,
          (c.get("gpu.validation.errors"), c.get("gpu.validation.warnings")))
    return shot, c


shot, counters = run("perf_overlay", ["--set", "perf.overlay=true", "--set", "perf.overlay_freeze=true"])
check("the ImGui layer was created for the overlay", counters.get("render.ui") == 1, counters.get("render.ui"))
golden = GOLDEN_DIR / f"perf_overlay_{SIZE[0]}x{SIZE[1]}.png"
if UPDATE:
    shutil.copyfile(shot, golden)
    print(f"updated {golden}")
else:
    result = subprocess.run([COMPARE, str(shot), str(golden), "--tolerance", "10", "--max-diff-fraction", "0.002", "--diff", str(WORK / "perf_overlay_diff.png")],
                            capture_output=True, text=True, timeout=60)
    check("perf_overlay: matches the golden image", result.returncode == 0, result.stdout + result.stderr)
    plain, _ = run("plain", [])
    differ = subprocess.run([COMPARE, str(shot), str(plain), "--tolerance", "10", "--max-diff-fraction", "0.0001"], capture_output=True, text=True, timeout=60)
    check("the overlay changes the pixels (the compare against the plain render must FAIL)", differ.returncode != 0, differ.stdout)

print(f"{len(failures)} failure(s)")
sys.exit(1 if failures else 0)
