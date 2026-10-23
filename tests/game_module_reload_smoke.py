#!/usr/bin/env python3
"""End-to-end test of game module hot reload (Task 8.3): the player runs with game.hot_reload, the module file is overwritten with another
build while it runs, and the entity keeps its component value while the new code takes over. Also: a broken file keeps the old module,
and a player without game.hot_reload ignores a changed file (the normal restart path).

Usage: game_module_reload_smoke.py <stok_player.exe> <module build 1 (.dll)> <module build 2 (.dll)> <not a module (.dll)>
"""
import json
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

PLAYER, V1, V2, BROKEN = (Path(a) for a in sys.argv[1:5])
failures = []


def check(name, ok, detail=""):
    print(("PASS " if ok else "FAIL ") + name + ("" if ok else "\n     " + str(detail)))
    if not ok:
        failures.append(name)


SCENE = {"format": "stok.scene", "version": 1, "entities": [{"id": "00000000000000000000000000000001",
         "components": {"Name": {"value": "Counted"}, "reload_probe.Counter": {"value": 1000, "legacy": 2.0}}}]}


def counter(path):
    return json.loads(path.read_text())["entities"][0]["components"]["reload_probe.Counter"]


with tempfile.TemporaryDirectory(prefix="stok_reload_") as tmp:
    tmp = Path(tmp)
    # a private copy of the player folder: the module is found next to the executable, and nothing here may touch the real bin/
    bindir = tmp / "bin"
    bindir.mkdir()
    for f in PLAYER.parent.glob("*.dll"):
        if f.name != "fps_game.dll":
            shutil.copy2(f, bindir / f.name)
    player = bindir / PLAYER.name
    shutil.copy2(PLAYER, player)
    module = bindir / "reload_probe.dll"
    shutil.copy2(V1, module)

    project = tmp / "proj"
    (project / "scenes").mkdir(parents=True)
    (project / "proj.stokproj").write_text(json.dumps({"name": "proj", "engineVersion": "0.2.0", "startScene": "scenes/main.scene",
                                                       "settings": {"gameModule": "reload_probe"}}))
    (project / "scenes" / "main.scene").write_text(json.dumps(SCENE))

    def start(tag, *extra):
        saved, stats = tmp / f"{tag}.scene", tmp / f"{tag}.json"
        p = subprocess.Popen([str(player), "--headless", "--project", str(project), "--user-dir", str(tmp / f"user_{tag}"),
                              "--scene", str(project / "scenes" / "main.scene"), "--save-scene", str(saved), "--stats", str(stats), *extra],
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        return p, saved, stats

    def finish(p, timeout=60):
        try:
            out, _ = p.communicate(timeout=timeout)
        except subprocess.TimeoutExpired:
            p.kill()
            out, _ = p.communicate()
            out += "\n<<timeout>>"
        return out

    # 1. a new build while the player runs: the player must exit by itself after the one reload (game.exit_after_reloads)
    p, saved, stats = start("reload", "--set", "game.hot_reload=true", "--set", "game.exit_after_reloads=1")
    time.sleep(2.0)  # the player is up and has ticked build 1 for a while
    shutil.copy2(V2, module)  # what a build does: overwrite the file the player was started with
    out = finish(p)
    check("the player exits after one reload with code 0", p.returncode == 0 and "reloaded" in out, out[-800:])
    if saved.exists():
        c = counter(saved)
        # started at 1000: build 1 added 1 per tick (about 60 per second), build 2 adds 10 per tick
        check("the component value survived the reload", c.get("value", 0) > 1000, c)
        check("the dropped field is gone, the new field has its default", "legacy" not in c and c.get("bonus") == 5.0, c)
    else:
        check("the scene was saved", False, out[-800:])
    flat = json.dumps(json.loads(stats.read_text())) if stats.exists() else ""
    check("stats: one reload, no failure", '"game.module.reloads": 1' in flat and '"game.module.reload_failures": 0' in flat, flat[-700:])

    # 2. a broken file: the old module keeps running, the failure is counted, and the player carries on (stopped by the run time)
    shutil.copy2(V1, module)
    p, saved, stats = start("broken", "--set", "game.hot_reload=true", "--set", "game.exit_after_reloads=1")
    time.sleep(2.0)
    shutil.copy2(BROKEN, module)
    out = finish(p)
    flat = json.dumps(json.loads(stats.read_text())) if stats.exists() else ""
    check("a file that is no module: reload fails, the old module stays, exit code 0",
          p.returncode == 0 and "reload failed" in out and '"game.module.reload_failures": 1' in flat and '"game.module.loaded": 1' in flat, out[-800:] + flat[-500:])
    if saved.exists():
        check("the old module kept counting (build 1 value above the start)", counter(saved).get("value", 0) > 1000, counter(saved))

    # 3. without game.hot_reload a changed file is ignored: a normal restart picks it up
    shutil.copy2(V1, module)
    p, saved, stats = start("off", "--frames", "400")
    time.sleep(0.5)
    shutil.copy2(V2, module)
    out = finish(p)
    flat = json.dumps(json.loads(stats.read_text())) if stats.exists() else ""
    check("hot reload off: no reload happens", p.returncode == 0 and "reloaded" not in out and '"game.module.reloads": 1' not in flat, out[-500:])
    # and a restart now runs build 2 (the field set of build 2)
    # (scene files are strict: the edit that dropped `legacy` from the module means the scene is edited too)
    SCENE["entities"][0]["components"]["reload_probe.Counter"] = {"value": 1000}
    (project / "scenes" / "main.scene").write_text(json.dumps(SCENE))
    p, saved, stats = start("restart", "--frames", "20")
    out = finish(p)
    check("a normal restart runs the new build", p.returncode == 0 and saved.exists() and "bonus" in counter(saved), out[-500:])

if failures:
    print(f"{len(failures)} check(s) failed")
    sys.exit(1)
print("all game module reload checks passed")
