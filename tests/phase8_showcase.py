#!/usr/bin/env python3
"""Phase 8 showcase (headless, no windows): engine DLL, game module, hot reload, data reload and the gameplay facade, each shown by running
the real test that proves it. Needs a built `dev` preset. Usage: python tests/phase8_showcase.py"""
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BIN = ROOT / "build" / "dev" / "bin"
TESTS = BIN / "stok_tests.exe"

STEPS = [
    ("8.1 Engine as a DLL", "game_module_smoke", "the player loads stok_engine.dll and the fps_game module (components + systems registered)"),
    ("8.2/8.3 Hot reload of the game module", "game_module_reload_smoke", "rebuild fps_game.dll while running: values kept, failed reload keeps the old module"),
    ("8.4 Reflection for data structs", "-tc=*Reflect*,*Data*", "plain structs/lists to JSON and back, errors with file and field path"),
    ("8.5 Data files reload on change", "data_reload_smoke", "edit project://data/alarm.json while running; broken file keeps the last good data"),
    ("8.6 Gameplay facade (door + alarm)", "door_alarm_scenario", "a trigger starts alarm.json: siren, door opens, motor, siren (deterministic --fixed-dt)"),
]


def run(args):
    r = subprocess.run(args, cwd=ROOT, capture_output=True, text=True, timeout=600)
    return r.returncode, r.stdout + r.stderr


def main():
    if not TESTS.exists() or shutil.which("ctest") is None:
        print("build the dev preset first: cmake --preset dev && cmake --build --preset dev (run from a VS developer shell)")
        return 1
    print("=" * 78 + "\n PHASE 8 SHOWCASE: engine DLL, game module, data files, gameplay facade\n" + "=" * 78)
    bad = 0
    for title, what, text in STEPS:
        if what.startswith("-tc="):
            code, out = run([str(TESTS), what])
            m = re.search(r"test cases: .*", out)
            detail = m.group(0) if m else out[-200:]
        else:
            code, out = run(["ctest", "--preset", "dev", "-R", f"^{what}$", "--output-on-failure"])
            m = re.search(r"\d+% tests passed.*", out)
            detail = m.group(0) if m else out[-200:]
            log = re.search(r"sound log: (.*)", out)
            if log:
                detail += f"\n      sound log (name@seconds): {log.group(1).strip()}"
        ok = code == 0
        bad += not ok
        print(f"\n[{'PASS' if ok else 'FAIL'}] {title}\n      {text}\n      {detail}")
    print("\n" + "=" * 78)
    print("all Phase 8 checks passed" if not bad else f"{bad} step(s) failed")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
