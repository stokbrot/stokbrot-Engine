#!/usr/bin/env python3
"""The menu tutorial (docs/TUTORIAL_MENUS_PLAYER_SAVES.html) end to end (Task H6).

Installs the SDK, makes a project with the editor's own commands (Plane, New Component, Create > UI Document), writes the code blocks of the
tutorial page (every <pre data-file="..."> in the HTML) over the generated files, builds them at /W4 /WX against the SDK and runs the player
headless: a scripted click on Start, a walk to the door and E. The run must end in level2 with a freshly made player, no errors.
Needs a VS developer shell (cl, ninja) and the release preset, like sdk_scenario.py.

Usage: tutorial_scenario.py <build dir> <repository root>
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

page = (REPO / "docs" / "TUTORIAL_MENUS_PLAYER_SAVES.html").read_text(encoding="utf-8")
blocks = {m.group(1): html.unescape(m.group(2)) for m in re.finditer(r'<pre data-file="([^"]+)">(.*?)</pre>', page, re.S)}
check("the page has the two code files", sorted(blocks) == ["code/src/level_door.cpp", "code/src/main_menu.cpp"], sorted(blocks))

with tempfile.TemporaryDirectory(prefix="stok_tut_") as tmp:
    tmp = Path(tmp)
    sdk, games, user = tmp / "sdk", tmp / "games", tmp / "user"
    games.mkdir()
    r = run(["cmake", "--install", BUILD, "--prefix", sdk])
    check("cmake --install succeeds", r.returncode == 0, r.stdout[-600:] + r.stderr[-600:])
    bin_dir = sdk / "bin"
    editor = bin_dir / "stok_editor.exe"

    r = run([editor, "--new-project", "MenuDemo", "--dir", games, "--user-dir", user])
    project = games / "MenuDemo"
    check("New project", r.returncode == 0 and (project / "MenuDemo.stokproj").exists(), r.stdout[-400:] + r.stderr[-400:])

    # lesson 1 to 2 and 5: Plane, Create > UI Document > Main Menu, New Component x2, saved
    r = run([editor, "--headless", "--user-dir", user, "--project", project / "MenuDemo.stokproj", "--frames", "40",
             "--test-do", "3:add_plane", "--test-do", "4:new_ui:main_menu:main_menu", "--test-do", "5:new_component:MainMenu",
             "--test-do", "6:new_component:LevelDoor", "--test-do", "8:save"])
    for f in ("ui/main_menu.rml", "ui/main_menu.rcss", "code/src/main_menu.cpp", "code/src/level_door.cpp"):
        check(f"the editor wrote {f}", (project / f).exists(), r.stdout[-400:] + r.stderr[-400:])
    for f, text in blocks.items():
        (project / f).write_text(text, encoding="utf-8", newline="\n")

    build = tmp / "code_build"
    r = run(["cmake", "-S", project / "code", "-B", build, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", f"-DCMAKE_PREFIX_PATH={sdk}"])
    check("the tutorial code configures", r.returncode == 0, r.stdout[-800:] + r.stderr[-800:])
    r = run(["cmake", "--build", build])
    check("the tutorial code builds (stok_add_game_module compiles at /W4 /WX)", r.returncode == 0, r.stdout[-2000:] + r.stderr[-800:])

    # scenes: the menu and the door entity (what Add Component does), level2 is the plain scene
    scene_file = project / "scenes" / "main.scene"
    scene = json.loads(scene_file.read_text(encoding="utf-8"))
    level2 = json.loads(json.dumps(scene))

    def entity(name, eid, position, components):
        comps = {"Name": {"value": name},
                 "Transform": {"position": position, "rotation": [0.0, 0.0, 0.0, 1.0], "scale": [1.0, 1.0, 1.0]}}
        comps.update(components)
        return {"components": comps, "id": f"{eid:032x}"}

    level2["entities"].append(entity("level2_marker", 0xA0001, [0.0, 0.5, 0.0], {}))
    (project / "scenes" / "level2.scene").write_text(json.dumps(level2, indent=2), encoding="utf-8")
    scene["entities"].append(entity("menu", 0xB0001, [0.0, 0.0, 0.0], {"MenuDemo.MainMenu": {}}))
    scene["entities"].append(entity("door", 0xB0002, [0.0, 1.0, -1.0], {"MenuDemo.LevelDoor": {"level": "scenes/level2.scene", "reach": 2.5}}))
    scene_file.write_text(json.dumps(scene, indent=2), encoding="utf-8")

    events = [{"frame": 20, "type": "mouse_move", "dx": 0, "dy": 0, "x": 640, "y": 276},
              {"frame": 22, "type": "mouse_down", "button": "Left"}, {"frame": 23, "type": "mouse_up", "button": "Left"},
              {"frame": 50, "type": "key_down", "key": "E"}, {"frame": 51, "type": "key_up", "key": "E"}]
    (tmp / "input.json").write_text(json.dumps({"events": events}))

    def play(tag, frames, with_input):
        stats_file, saved = tmp / f"{tag}.json", tmp / f"{tag}.scene"
        cmd = [bin_dir / "stok_player.exe", "--headless", "--headless-vulkan", "--project", project / "MenuDemo.stokproj", "--user-dir", user / tag,
               "--frames", frames, "--fixed-dt", repr(1.0 / 60.0), "--stats", stats_file, "--save-scene", saved,
               "--set", "render.width=1280", "--set", "render.height=720", "--set", "gpu.validation=true"]
        if with_input:
            cmd += ["--input-script", tmp / "input.json"]
        r = run(cmd)
        stats = json.loads(stats_file.read_text()) if stats_file.exists() else {}
        names = [e["components"].get("Name", {}).get("value") for e in json.loads(saved.read_text())["entities"]] if saved.exists() else []
        return r, stats.get("counters", {}), names

    r, c, names = play("menu_only", 40, False)
    check("the menu shows first and the game module loaded", r.returncode == 0 and c.get("game.module.loaded") == 1 and c.get("game.module.components") == 2,
          (r.stdout + r.stderr)[-600:])
    check("without a click there is no player", "player" not in names, names)

    r, c, names = play("full", 120, True)
    check("the full run exits 0", r.returncode == 0, (r.stdout + r.stderr)[-800:])
    check("one level switch", c.get("game.level_loads") == 1, c.get("game.level_loads"))
    check("the run ends in level2 with a new player", "level2_marker" in names and "player" in names and "door" not in names and "menu" not in names, names)
    check("zero errors", c.get("log.errors") == 0 and c.get("gpu.validation.errors") == 0, {k: v for k, v in c.items() if "error" in k})

print(f"{len(failures)} failure(s)")
sys.exit(1 if failures else 0)
