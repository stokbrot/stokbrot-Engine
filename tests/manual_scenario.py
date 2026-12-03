#!/usr/bin/env python3
"""The runnable examples of the engine manual (docs/manual/manual.html) end to end (Task 13.10).

Installs the SDK, makes a project with the editor's own commands, writes every <pre data-file="..."> block of the manual into the project,
builds them at /W4 /WX against the SDK and runs the player headless with one entity per example component. Spinner must have turned,
Lifetime must have removed itself, FacadeTour must have passed its checks; no logged errors, no validation errors.
Needs a VS developer shell (cl, ninja) and the release preset, like sdk_scenario.py.

Usage: manual_scenario.py <build dir> <repository root>
"""
import html
import json
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

BUILD, REPO = Path(sys.argv[1]), Path(sys.argv[2])
failures = []


def check(name, ok, detail=""):
    print(("PASS " if ok else "FAIL ") + name + ("" if ok else "\n     " + str(detail)))
    if not ok:
        failures.append(name)


def run(args, **kw):
    return subprocess.run([str(a) for a in args], capture_output=True, text=True, timeout=1500, **kw)


if shutil.which("cl") is None or shutil.which("ninja") is None:
    print("SKIP: cl or ninja not on PATH (run from a VS developer shell)")
    sys.exit(77)

page = (REPO / "docs" / "manual" / "manual.html").read_text(encoding="utf-8")
blocks = {m.group(1): html.unescape(m.group(2)) for m in re.finditer(r'<pre data-file="([^"]+)">(.*?)</pre>', page, re.S)}
check("the manual has its example files", sorted(blocks) == ["code/src/manual_lifetime.cpp", "code/src/manual_spinner.cpp", "code/src/manual_tour.cpp"], sorted(blocks))

with tempfile.TemporaryDirectory(prefix="stok_manual_") as tmp:
    tmp = Path(tmp)
    sdk, games, user = tmp / "sdk", tmp / "games", tmp / "user"
    games.mkdir()
    r = run(["cmake", "--install", BUILD, "--prefix", sdk])
    check("cmake --install succeeds", r.returncode == 0, r.stdout[-600:] + r.stderr[-600:])
    bin_dir = sdk / "bin"
    editor = bin_dir / "stok_editor.exe"

    r = run([editor, "--new-project", "ManualDemo", "--dir", games, "--user-dir", user])
    project = games / "ManualDemo"
    check("New project", r.returncode == 0 and (project / "ManualDemo.stokproj").exists(), r.stdout[-400:] + r.stderr[-400:])

    r = run([editor, "--headless", "--user-dir", user, "--project", project / "ManualDemo.stokproj", "--frames", "30",
             "--test-do", "3:add_plane", "--test-do", "8:save"])
    for f, text in blocks.items():  # the code folder globs src/*.cpp
        (project / f).write_text(text, encoding="utf-8", newline="\n")

    build = tmp / "code_build"
    r = run(["cmake", "-S", project / "code", "-B", build, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", f"-DCMAKE_PREFIX_PATH={sdk}"])
    check("the example code configures", r.returncode == 0, r.stdout[-800:] + r.stderr[-800:])
    r = run(["cmake", "--build", build])
    check("the example code builds (stok_add_game_module compiles at /W4 /WX)", r.returncode == 0, r.stdout[-2000:] + r.stderr[-800:])

    scene_file = project / "scenes" / "main.scene"
    scene = json.loads(scene_file.read_text(encoding="utf-8"))

    def entity(name, eid, position, components):
        comps = {"Name": {"value": name},
                 "Transform": {"position": position, "rotation": [0.0, 0.0, 0.0, 1.0], "scale": [1.0, 1.0, 1.0]}}
        comps.update(components)
        return {"components": comps, "id": f"{eid:032x}"}

    scene["entities"].append(entity("spinner", 0xC0001, [0.0, 1.0, 0.0], {"ManualDemo.Spinner": {"degreesPerSecond": 90.0}}))
    scene["entities"].append(entity("short_life", 0xC0002, [2.0, 1.0, 0.0], {"ManualDemo.Lifetime": {"seconds": 0.5}}))
    scene["entities"].append(entity("tour", 0xC0003, [0.0, 1.0, 3.0], {"ManualDemo.FacadeTour": {}}))
    scene_file.write_text(json.dumps(scene, indent=2), encoding="utf-8")

    stats_file, saved = tmp / "stats.json", tmp / "saved.scene"
    r = run([bin_dir / "stok_player.exe", "--headless", "--headless-vulkan", "--project", project / "ManualDemo.stokproj", "--user-dir", user / "play",
             "--frames", 120, "--fixed-dt", repr(1.0 / 60.0), "--stats", stats_file, "--save-scene", saved,
             "--set", "render.width=1280", "--set", "render.height=720", "--set", "gpu.validation=true"])
    check("the run exits 0", r.returncode == 0, (r.stdout + r.stderr)[-800:])
    stats = json.loads(stats_file.read_text()) if stats_file.exists() else {}
    c = stats.get("counters", {})
    check("the module loaded with 3 components", c.get("game.module.loaded") == 1 and c.get("game.module.components") == 3, {k: v for k, v in c.items() if k.startswith("game.module")})
    ents = {e["components"].get("Name", {}).get("value"): e for e in json.loads(saved.read_text())["entities"]} if saved.exists() else {}
    check("Spinner turned its entity", "spinner" in ents and ents["spinner"]["components"]["Transform"]["rotation"][1] != 0.0,
          ents.get("spinner", {}).get("components", {}).get("Transform"))
    check("Lifetime removed its entity", "short_life" not in ents, list(ents))
    tour = ents.get("tour", {}).get("components", {}).get("ManualDemo.FacadeTour", {})
    check("FacadeTour ran and passed its checks", tour.get("ticks", 0) >= 10 and tour.get("checks", 0) >= 2, tour)
    check("the tour marker was cleaned up", "tour_marker" not in ents, list(ents))
    check("zero errors", c.get("log.errors") == 0 and c.get("gpu.validation.errors") == 0, {k: v for k, v in c.items() if "error" in k})

print(f"{len(failures)} failure(s)")
sys.exit(1 if failures else 0)
