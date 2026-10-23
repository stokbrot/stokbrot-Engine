#!/usr/bin/env python3
"""End-to-end test of data reload (Task 8.5): the player runs a project whose game module follows project://data/tuning.json. Editing the file
changes the running value within a second; a broken file keeps the last good value and reports file and field. Game module hot reload is
NOT enabled in any run: data reload works on its own.

Usage: data_reload_smoke.py <stok_player.exe> <data_probe module (.dll)>
"""
import json
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

PLAYER, MODULE = (Path(a) for a in sys.argv[1:3])
failures = []


def check(name, ok, detail=""):
    print(("PASS " if ok else "FAIL ") + name + ("" if ok else "\n     " + str(detail)))
    if not ok:
        failures.append(name)


SCENE = {"format": "stok.scene", "version": 1, "entities": [{"id": "00000000000000000000000000000001",
         "components": {"Name": {"value": "Counted"}, "data_probe.Counter": {"value": 0}}}]}


def tuning(speed):
    return json.dumps({"$type": "data_probe.Tuning", "speed": speed, "label": "x"})


def counter(path):
    return json.loads(path.read_text())["entities"][0]["components"]["data_probe.Counter"]["value"]


with tempfile.TemporaryDirectory(prefix="stok_data_") as tmp:
    tmp = Path(tmp)
    bindir = tmp / "bin"
    bindir.mkdir()
    for f in PLAYER.parent.glob("*.dll"):
        if f.name != "fps_game.dll":
            shutil.copy2(f, bindir / f.name)
    player = bindir / PLAYER.name
    shutil.copy2(PLAYER, player)
    shutil.copy2(MODULE, bindir / "data_probe.dll")

    project = tmp / "proj"
    (project / "scenes").mkdir(parents=True)
    (project / "data").mkdir()
    (project / "proj.stokproj").write_text(json.dumps({"name": "proj", "engineVersion": "0.2.0", "startScene": "scenes/main.scene",
                                                       "settings": {"gameModule": "data_probe"}}))
    (project / "scenes" / "main.scene").write_text(json.dumps(SCENE))
    data_file = project / "data" / "tuning.json"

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

    def stats_of(path):
        return json.loads(path.read_text()) if path.exists() else {}

    def counters(path):
        s = stats_of(path)
        return s.get("counters", s)

    # 1. an edit while the player runs: the value follows within a second (the player exits by itself after the one reload)
    data_file.write_text(tuning(7))
    p, saved, stats = start("edit", "--set", "data.exit_after_reloads=1")
    time.sleep(2.0)  # up and ticking with 7
    t0 = time.monotonic()
    data_file.write_text(tuning(42))
    out = finish(p)
    elapsed = time.monotonic() - t0
    check("the player exits after the data reload with code 0", p.returncode == 0 and "reloaded" in out, out[-800:])
    check("the running value changed to the edited one", saved.exists() and counter(saved) == 42, counter(saved) if saved.exists() else out[-500:])
    check("edit to exit (reload, frame, save, shutdown) took under 2 s", elapsed < 2.0, elapsed)
    print(f"     edit to exit: {elapsed:.2f} s")
    c = counters(stats)
    check("stats: one reload, no failure", c.get("data.reloads") == 1 and c.get("data.reload_failures") == 0 and c.get("data.loaded") == 1, c)

    # 2. a broken file: the last good value keeps running, file and field are reported
    data_file.write_text(tuning(7))
    p, saved, stats = start("broken", "--set", "data.exit_after_reloads=1")
    time.sleep(2.0)
    data_file.write_text(json.dumps({"$type": "data_probe.Tuning", "speed": "fast"}))
    out = finish(p)
    check("a broken file is reported with file and field", p.returncode == 0 and "tuning.json: speed: expects a number" in out, out[-800:])
    check("the last good data keeps running (7)", saved.exists() and counter(saved) == 7, counter(saved) if saved.exists() else out[-500:])
    c = counters(stats)
    check("stats: one failure and one error", c.get("data.reload_failures") == 1 and c.get("data.errors") == 1 and c.get("data.loaded") == 1, c)

    # 3. a file broken at startup: no data, no crash; the module's game module hot reload is off in all runs (data reload stands on its own)
    data_file.write_text(json.dumps({"$type": "data_probe.Tuning", "speed": 5000}))
    p, saved, stats = start("startup", "--frames", "30")
    out = finish(p)
    check("a file broken at startup: the player runs on, the value stays 0", p.returncode == 0 and saved.exists() and counter(saved) == 0 and "speed: the value is outside the range" in out,
          out[-800:])

    # 4. data.hot_reload=false: the edit is ignored
    data_file.write_text(tuning(7))
    p, saved, stats = start("off", "--frames", "400", "--set", "data.hot_reload=false")
    time.sleep(0.5)
    data_file.write_text(tuning(99))
    out = finish(p)
    check("data.hot_reload=false: the edit is not picked up", p.returncode == 0 and saved.exists() and counter(saved) == 7, counter(saved) if saved.exists() else out[-500:])

if failures:
    print(f"{len(failures)} check(s) failed")
    sys.exit(1)
print("all data reload checks passed")
