#!/usr/bin/env python3
"""Scenario test of the folder export (Task 9.11): `stok_cooker export` into a temp folder, then the exported stok_player.exe is started from
ANOTHER temp folder with no --project (it finds the game through stok_launch.txt) and plays the level of Task 9.10 from the menu to the end screen.

Since Task 12.2 the export holds game/<name>.stokproj + game/<name>.stokpak and nothing loose (decision 113). Checks: no loose scenes or cooked
files, no sources, no pdb; nothing in it names the repository; the zip (--zip) lists the same files; the MSVC runtime is app-local; the exported player
runs the level from a READ-ONLY folder (icacls deny write) with zero errors and zero validation errors; the end slot says the objective is done.
The enemy damage and the magazine are fixed in the SOURCE copy before the export (no god mode), as level_scenario.py does.

Usage: export_scenario.py <stok_player.exe> <stok_cooker.exe> <fps_game module (.dll)> <fps_game project folder>
"""
import json
import shutil
import subprocess
import sys
import getpass
import zipfile
import tempfile
from pathlib import Path

PLAYER, COOKER, MODULE, GAME_PROJECT = (Path(a) for a in sys.argv[1:5])
BIN = PLAYER.parent
failures = []
TICK = 1.0 / 60.0
START_BUTTON = (640, 296)
ENEMY = {"damage": 0.5, "aimError": 0.04, "corpseSeconds": 500.0, "attackRange": 3.0}
GUN = {"magazine": 100, "reserve": 1000, "spread": 0.0}
SWEEP_PIXELS, SWEEP_STEPS = 3, 12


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


with tempfile.TemporaryDirectory(prefix="stok_export_") as tmp:
    tmp = Path(tmp)
    # a copy of the project to cook in, so the repository's .cache is left alone; the bin folder is the build's (the cooker copies from it)
    source = tmp / "source"
    shutil.copytree(GAME_PROJECT, source, ignore=shutil.ignore_patterns("code", ".cache"))
    for name, fix in (("enemy.json", ENEMY), ("weapon.json", GUN)):
        data_file = source / "data" / name
        data_file.write_text(json.dumps({**json.loads(data_file.read_text()), **fix}))
    out = tmp / "export"
    r = subprocess.run([str(COOKER), "export", "--project", str(source), "--out", str(out), "--bin", str(BIN), "--zip"], capture_output=True, text=True, timeout=900)
    print(r.stdout.strip()[-300:])
    check("stok_cooker export succeeds", r.returncode == 0, r.stdout[-500:] + r.stderr[-500:])
    again = subprocess.run([str(COOKER), "export", "--project", str(source), "--out", str(out), "--bin", str(BIN)], capture_output=True, text=True, timeout=900)
    check("exporting into a folder that is not empty is refused", again.returncode != 0, again.stdout[-300:] + again.stderr[-300:])

    names = {p.name for p in out.iterdir()} if out.is_dir() else set()
    check("the folder holds the player, the module, the engine DLL, the app-local MSVC runtime and the launch file",
          {"stok_player.exe", MODULE.name, "stok_engine.dll", "stok_launch.txt", "game", "vcruntime140.dll"} <= names, sorted(names))
    check("engine_assets and shaders are not loose (they are in the pak)", "engine_assets" not in names and "shaders" not in names, sorted(names))
    game = out / "game"
    check("game/ holds only the project file and the pak", sorted(p.name for p in game.iterdir()) == ["fps_game.stokpak", "fps_game.stokproj"] if game.is_dir() else False,
          sorted(p.name for p in game.iterdir()) if game.is_dir() else None)
    check("no sources: no loose scenes or cooked files, no assets/ or code/, no pdb or ilk", not list(out.rglob("*.scene")) and not list(out.rglob("*.stok"))
          and not (game / "assets").exists() and not (game / "code").exists() and not list(out.rglob("*.pdb")) and not list(out.rglob("*.ilk")))
    check("the pak is bigger than 1 MB", (game / "fps_game.stokpak").stat().st_size > 1_000_000 if (game / "fps_game.stokpak").exists() else False)
    repo = str(GAME_PROJECT.parent.parent.resolve()).replace("\\", "/").lower()
    leaks = []
    for f in [game / "fps_game.stokproj", out / "stok_launch.txt"]:
        if repo in f.read_text(errors="replace").replace("\\\\", "/").replace("\\", "/").lower():
            leaks.append(f.name)
    pak_bytes = (game / "fps_game.stokpak").read_bytes()
    if repo.encode() in pak_bytes.lower() or repo.replace("/", "\\").encode() in pak_bytes.lower():
        leaks.append("fps_game.stokpak")
    check("no file names the repository path", not leaks, leaks)

    zip_file = Path(str(out) + ".zip")
    check("--zip wrote the archive", zip_file.exists() and zip_file.stat().st_size > 1_000_000, "missing" if not zip_file.exists() else zip_file.stat().st_size)
    if zip_file.exists():
        in_zip = sorted(n.lstrip("./") for n in zipfile.ZipFile(zip_file).namelist() if not n.endswith("/"))
        on_disk = sorted(p.relative_to(out).as_posix() for p in out.rglob("*") if p.is_file())
        check("the zip lists the same files as the folder", in_zip == on_disk, (set(in_zip) ^ set(on_disk)))

    # the same walk as level_scenario.py (see there for the timing)
    events = click(5, *START_BUTTON) + key(20, 262, "W") + [{"frame": 330, "type": "mouse_down", "button": "Left"}, {"frame": 1500, "type": "mouse_up", "button": "Left"}]
    events += sweep(340, 1500) + key(1700, 2150, "W")
    script = tmp / "input.json"
    script.write_text(json.dumps({"version": 1, "events": events}))
    elsewhere = tmp / "elsewhere"  # the working directory: nothing of the repo or the export is relative to it
    elsewhere.mkdir()
    user, stats_file, saved = tmp / "user", tmp / "stats.json", tmp / "saved.scene"
    # the folder is made read-only for this user (deny create/write, keep delete so the temp cleanup works after the deny is removed)
    me = getpass.getuser()
    deny = f"{me}:(OI)(CI)(WD,AD,WEA,WA)"
    subprocess.run(["icacls", str(out), "/deny", deny], capture_output=True, check=True)
    try:
        try:
            (out / "game" / "probe.txt").write_text("x")
            check("the export folder is read-only for the test", False, "a file could be created")
        except OSError:
            check("the export folder is read-only for the test", True)
        r = subprocess.run([str(out / "stok_player.exe"), "--headless", "--headless-vulkan", "--user-dir", str(user), "--frames", "2300", "--fixed-dt", repr(TICK),
                            "--input-script", str(script), "--save-scene", str(saved), "--stats", str(stats_file),
                            "--set", "render.width=1280", "--set", "render.height=720", "--set", "gpu.validation=true"],
                           capture_output=True, text=True, timeout=900, cwd=elsewhere)
    finally:
        subprocess.run(["icacls", str(out), "/remove:d", me], capture_output=True)
    text = r.stdout + r.stderr
    check("the exported player exits 0", r.returncode == 0, text[-800:])
    st = json.loads(stats_file.read_text()) if stats_file.exists() else {}
    c = st.get("counters", {})
    check("no errors, zero validation errors", c.get("log.errors") == 0 and c.get("log.critical") == 0 and c.get("gpu.validation.errors") == 0,
          {k: v for k, v in c.items() if "error" in k or "critical" in k})
    check("it opened the project inside the export (no --project given)", "project: Fps Game" in text and st.get("run", {}).get("project", "Fps Game") == "Fps Game", text[:400])
    check("the game module loaded from the export", c.get("game.module.loaded") == 1, c.get("game.module.loaded"))
    check("the text output names no repository path", repo not in text.replace("\\", "/").lower(), text[:600])
    end = user / "saves" / "end.save"
    progress = json.loads(end.read_text()).get("progress", {}) if end.exists() else {}
    check("the playthrough reached the end screen (end slot, objective done)", progress.get("objective") == "done", progress)

print(f"{len(failures)} failure(s)")
sys.exit(1 if failures else 0)
