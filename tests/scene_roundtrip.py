#!/usr/bin/env python3
"""Build a scene in code, save it, load it in a new player process, render it and save it again (Task 4.5b).

Usage: scene_roundtrip.py <stok_tests.exe> <stok_player.exe> <stok_cooker.exe> <stok_golden_compare.exe> <sandbox project> <golden folder>

1. stok_tests writes a scene (built in code) to a file; 2. a player process loads it, renders it and re-saves it with --save-scene;
3. a second player process loads the re-saved file and saves again. All three files must be byte-identical, and both screenshots must be equal and match tests/golden/scene_roundtrip_160x120.png
(STOK_UPDATE_GOLDEN=1 rewrites that golden from this run).
"""
import filecmp
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

TESTS, PLAYER, COOKER, COMPARE, SANDBOX, GOLDEN_DIR = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4], Path(sys.argv[5]), Path(sys.argv[6])
failures = []


def check(name, condition, detail=""):
    print(f"{'PASS' if condition else 'FAIL'}: {name}" + (f"  ({detail})" if detail and not condition else ""))
    if not condition:
        failures.append(name)


def player(tmp, project, name, scene, save):
    args = [PLAYER, "--headless", "--user-dir", str(tmp / "user"), "--project", str(project), "--frames", "3", "--fixed-dt", "0.016666667",
            "--stats", str(tmp / f"{name}.json"), "--set", "gpu.validation=true", "--set", "render.width=160", "--set", "render.height=120",
            "--set", "render.debug_view=base_color", "--scene", str(scene), "--save-scene", str(save), "--screenshot", str(tmp / f"{name}.png")]
    return subprocess.run(args, capture_output=True, text=True, timeout=120)


with tempfile.TemporaryDirectory(prefix="stok_scene_roundtrip_") as tmp:
    tmp = Path(tmp)
    project = tmp / "project"
    shutil.copytree(SANDBOX, project, ignore=shutil.ignore_patterns(".cache"))
    check("scan exits 0", subprocess.run([COOKER, "scan", "--project", str(project), "--fix"], capture_output=True, timeout=120).returncode == 0)
    check("cook exits 0", subprocess.run([COOKER, "cook", "--project", str(project)], capture_output=True, timeout=120).returncode == 0)

    built = tmp / "built.scene"
    env = dict(os.environ, STOK_E2E_SCENE_OUT=str(built))
    writer = subprocess.run([TESTS, "-tc=Scene e2e writer*"], capture_output=True, text=True, env=env, timeout=120)
    check("the writer test saved a scene built in code", writer.returncode == 0 and built.exists(), writer.stdout[-400:] + writer.stderr[-400:])

    first, second = tmp / "first.scene", tmp / "second.scene"
    r1 = player(tmp, project, "run1", built, first)
    check("player 1 loads, renders and saves", r1.returncode == 0 and first.exists(), (r1.stdout + r1.stderr)[-600:])
    r2 = player(tmp, project, "run2", first, second)
    check("player 2 loads the re-saved file and saves again", r2.returncode == 0 and second.exists(), (r2.stdout + r2.stderr)[-600:])
    if built.exists():
        check("the saved scene holds the game component fps_game.Health (Task 4.7); the player was built without the game",
              '"fps_game.Health"' in built.read_text())
    if built.exists() and first.exists() and second.exists():
        check("built file == re-saved file (byte-identical)", filecmp.cmp(built, first, shallow=False))
        check("re-saved file == second re-save (byte-identical)", filecmp.cmp(first, second, shallow=False))
    for name in ("run1", "run2"):
        check(f"{name}: a screenshot was written", (tmp / f"{name}.png").exists())
    if (tmp / "run1.png").exists() and (tmp / "run2.png").exists():
        check("the two screenshots are identical", filecmp.cmp(tmp / "run1.png", tmp / "run2.png", shallow=False))
        golden = GOLDEN_DIR / "scene_roundtrip_160x120.png"
        if os.environ.get("STOK_UPDATE_GOLDEN"):
            shutil.copyfile(tmp / "run1.png", golden)
        compare = subprocess.run([COMPARE, str(tmp / "run1.png"), str(golden), "--tolerance", "2", "--diff", str(tmp / "diff.png")],
                                 capture_output=True, text=True)
        check("the screenshot matches the golden", compare.returncode == 0, compare.stdout + compare.stderr)

if failures:
    print(f"{len(failures)} check(s) failed")
    sys.exit(1)
print("all scene round trip checks passed")
