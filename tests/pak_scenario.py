#!/usr/bin/env python3
"""Pak scenario (Task 12.1b): the fps_game level played from a .stokpak alone.

The project is copied, its numbers fixed like level_scenario does, cooked and packed with `stok_cooker pack` (engine assets included). Then every
folder the game reads (scenes, ui, data, config, sounds, anim, particles, assets, .cache) and the engine_assets folder next to the exe are deleted, so
the only source left is `<project>.stokpak`. The same scripted playthrough as level_scenario run 1 must give the same result, with
vfs.archive.reads > 0, no hash failures and zero errors / validation errors.

Usage: pak_scenario.py <stok_player.exe> <stok_cooker.exe> <fps_game module (.dll)> <fps_game project folder>
"""
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

PLAYER, COOKER, MODULE, GAME_PROJECT = (Path(a) for a in sys.argv[1:5])
failures = []
TICK = 1.0 / 60.0
START_BUTTON = (640, 296)
ENEMY = {"damage": 0.5, "aimError": 0.04, "corpseSeconds": 500.0, "attackRange": 3.0}
SWEEP_PIXELS, SWEEP_STEPS = 3, 12
GUN = {"magazine": 100, "reserve": 1000, "spread": 0.0}
LOOSE_FOLDERS = ("scenes", "ui", "data", "config", "sounds", "anim", "particles", "loc", "assets", ".cache")


def check(name, ok, detail=""):
    print(("PASS " if ok else "FAIL ") + name + ("" if ok else "\n     " + str(detail)))
    if not ok:
        failures.append(name)


def click(frame, x, y):
    return [{"frame": frame, "type": "mouse_move", "dx": 0, "dy": 0, "x": x, "y": y},
            {"frame": frame + 2, "type": "mouse_down", "button": "Left"},
            {"frame": frame + 3, "type": "mouse_up", "button": "Left"}]


def sweep(first, last):
    out, direction, frame, i = [], 1, first, 0
    while frame < last:
        out.append({"frame": frame, "type": "mouse_move", "dx": direction * SWEEP_PIXELS, "dy": 0})
        i += 1
        if i % SWEEP_STEPS == 0:
            direction = -direction
        frame += 3
    return out


def key(down, up, name):
    return [{"frame": down, "type": "key_down", "key": name}, {"frame": up, "type": "key_up", "key": name}]


def components(scene, name):
    for e in json.loads(scene.read_text())["entities"]:
        if e["components"].get("Name", {}).get("value") == name:
            return e["components"]
    return {}


def enemies(scene):
    return [e["components"] for e in json.loads(scene.read_text())["entities"] if "fps_game.Enemy" in e["components"]]


with tempfile.TemporaryDirectory(prefix="stok_pak_") as tmp:
    tmp = Path(tmp)
    (tmp / "bin").mkdir()
    for f in PLAYER.parent.glob("*.dll"):
        if f.name != MODULE.name:
            shutil.copy2(f, tmp / "bin" / f.name)
    if (PLAYER.parent / "shaders").is_dir():  # the renderer's own SPIR-V folder stays loose; engine_assets goes into the pak
        shutil.copytree(PLAYER.parent / "shaders", tmp / "bin" / "shaders")
    shutil.copy2(PLAYER, tmp / "bin" / PLAYER.name)
    shutil.copy2(MODULE, tmp / "bin" / MODULE.name)
    project = tmp / "project"
    shutil.copytree(GAME_PROJECT, project, ignore=shutil.ignore_patterns("code", ".cache"))
    enemy_data = json.loads((project / "data" / "enemy.json").read_text())
    (project / "data" / "enemy.json").write_text(json.dumps({**enemy_data, **ENEMY}))
    gun_data = json.loads((project / "data" / "weapon.json").read_text())
    (project / "data" / "weapon.json").write_text(json.dumps({**gun_data, **GUN}))

    pak = project / "fps_game.stokpak"
    packed = subprocess.run([str(COOKER), "pack", "--project", str(project), "--out", str(pak), "--engine", str(PLAYER.parent / "engine_assets")],
                            capture_output=True, text=True, timeout=900)
    check("stok_cooker pack exits 0", packed.returncode == 0, packed.stdout[-500:] + packed.stderr[-500:])
    check("the pak exists", pak.exists() and pak.stat().st_size > 1000)

    for name in LOOSE_FOLDERS:
        target = project / name
        if target.is_dir():
            shutil.rmtree(target)
    left = sorted(p.name for p in project.iterdir())
    check("only the project file and the pak are left in the project folder", left == ["fps_game.stokpak", "fps_game.stokproj"], left)

    user = tmp / "user"
    saved, stats_file, script = tmp / "play.scene", tmp / "play.json", tmp / "input.json"
    PLAY = 2300
    events = click(5, *START_BUTTON) + key(20, 262, "W") + [{"frame": 330, "type": "mouse_down", "button": "Left"}, {"frame": 1500, "type": "mouse_up", "button": "Left"}]
    events += sweep(340, 1500)
    events += key(1700, 2150, "W")
    script.write_text(json.dumps({"version": 1, "events": events}))
    r = subprocess.run([str(tmp / "bin" / PLAYER.name), "--headless", "--headless-vulkan", "--project", str(project), "--user-dir", str(user),
                        "--frames", str(PLAY), "--fixed-dt", repr(TICK), "--input-script", str(script), "--save-scene", str(saved), "--stats", str(stats_file),
                        "--set", "render.width=1280", "--set", "render.height=720", "--set", "gpu.validation=true"],
                       capture_output=True, text=True, timeout=900)
    out = r.stdout + r.stderr
    st = json.loads(stats_file.read_text()) if stats_file.exists() else {}
    c = st.get("counters", {})
    check("the playthrough from the pak exits 0", r.returncode == 0, out[-1200:])
    check("zero log errors and zero validation errors", c.get("log.errors") == 0 and c.get("log.critical") == 0 and c.get("gpu.validation.errors") == 0,
          {k: v for k, v in c.items() if "error" in k or "critical" in k})
    check("the archive was mounted and read from (vfs.archive.mounts, vfs.archive.reads)", c.get("vfs.archive.mounts", 0) >= 1 and c.get("vfs.archive.reads", 0) > 50,
          {k: v for k, v in c.items() if k.startswith("vfs.")})
    check("no archive hash failures", c.get("vfs.archive.hashFailures") == 0, c.get("vfs.archive.hashFailures"))
    check("the game module was loaded", "game module fps_game" in out, out[-400:])

    def slot(name):
        path = user / "saves" / f"{name}.save"
        return json.loads(path.read_text()) if path.exists() else None

    start, mid, end = slot("start"), slot("checkpoint"), slot("end")
    check("Start from the menu (read from the pak) wrote the start slot", bool(start) and start.get("progress", {}).get("objective") == "find_panel", start and start.get("progress"))
    check("clearing the ambush wrote a checkpoint (data files and enemies from the pak)",
          bool(mid) and mid["progress"].get("objective") == "exit" and mid["progress"].get("waves_done") == "2", mid and mid.get("progress"))
    check("the exit wrote the end slot", bool(end) and end["progress"].get("objective") == "done", end and end.get("progress"))
    foes = enemies(saved) if saved.exists() else []
    check("all four ambush enemies are dead", len(foes) == 4 and all(e["fps_game.Enemy"].get("state") == 5 for e in foes), [e["fps_game.Enemy"].get("state") for e in foes])
    check("the click reached the menu from the pak's ui documents (ui.events)", c.get("ui.events", 0) >= 1, c.get("ui.events"))

print(f"{len(failures)} failure(s)")
sys.exit(1 if failures else 0)
