#!/usr/bin/env python3
"""Scenario test of the gameplay facade (Task 8.6): fps_game's door and alarm run in the real player from the game module plus the data file
project://data/alarm.json, with --fixed-dt so the run is deterministic.

A mover named "player" walks at 2 m/s towards a trigger (radius 2) and sets it off at x = -2 (tick 120). The alarm then plays the steps of
alarm.json: siren at +0 s, "door.open" at +1 s, door motor sound at +1.5 s, siren at +3 s. The door slides up 3 m at 2 m/s.
A second run with another alarm.json (no door.open step) leaves the door shut: the behaviour comes from the data file.

Usage: door_alarm_scenario.py <stok_player.exe> <fps_game module (.dll)> <fps_game project folder>
"""
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

PLAYER, MODULE, GAME_PROJECT = (Path(a) for a in sys.argv[1:4])
failures = []
TICK = 1.0 / 60.0


def check(name, ok, detail=""):
    print(("PASS " if ok else "FAIL ") + name + ("" if ok else "\n     " + str(detail)))
    if not ok:
        failures.append(name)


def entity(n, name, position, **components):
    comps = {"Name": {"value": name}, "Transform": {"position": position, "rotation": [0, 0, 0, 1], "scale": [1, 1, 1]}}
    comps.update(components)
    return {"id": f"{n:032x}", "components": comps}


SCENE = {"format": "stok.scene", "version": 1, "entities": [
    entity(1, "player", [-6, 1, 0], **{"fps_game.Mover": {"velocity": [2, 0, 0]}}),
    entity(2, "trigger", [0, 1, 0], **{"fps_game.Trigger": {"watch": "player", "radius": 2.0, "event": "alarm.start"}}),
    entity(3, "alarm_panel", [0, 2, 0]),
    entity(4, "door", [0, 0, 3], **{"fps_game.Door": {"closedY": 0.0, "openHeight": 3.0, "speed": 2.0}}),
]}


def components(saved, name):
    for e in json.loads(saved.read_text())["entities"]:
        if e["components"].get("Name", {}).get("value") == name:
            return e["components"]
    return {}


def run(tmp, tag, alarm, frames):
    project = tmp / f"project_{tag}"
    shutil.copytree(GAME_PROJECT, project, ignore=shutil.ignore_patterns("code", ".cache"))
    (project / "scenes").mkdir(exist_ok=True)
    (project / "scenes" / "level.scene").write_text(json.dumps(SCENE))
    if alarm is not None:
        (project / "data" / "alarm.json").write_text(json.dumps(alarm))
    saved, stats = tmp / f"{tag}.scene", tmp / f"{tag}.json"
    r = subprocess.run([str(tmp / "bin" / PLAYER.name), "--headless", "--project", str(project), "--user-dir", str(tmp / f"user_{tag}"),
                        "--scene", str(project / "scenes" / "level.scene"), "--frames", str(frames), "--fixed-dt", repr(TICK),
                        "--save-scene", str(saved), "--stats", str(stats)], capture_output=True, text=True, timeout=120)
    return r, saved, json.loads(stats.read_text()) if stats.exists() else {}


with tempfile.TemporaryDirectory(prefix="stok_alarm_") as tmp:
    tmp = Path(tmp)
    (tmp / "bin").mkdir()
    for f in PLAYER.parent.glob("*.dll"):
        if f.name != MODULE.name:
            shutil.copy2(f, tmp / "bin" / f.name)
    shutil.copy2(PLAYER, tmp / "bin" / PLAYER.name)
    shutil.copy2(MODULE, tmp / "bin" / MODULE.name)

    # 1. the data file as shipped: 7 s of simulation
    r, saved, stats = run(tmp, "full", None, 420)
    out = r.stdout + r.stderr
    check("the player runs with the module and the data file", r.returncode == 0 and "game module fps_game" in out, out[-600:])
    run_values = stats.get("run", {})
    log = run_values.get("game.sound_log", "")
    print("     sound log:", log)
    # trigger at x = -2: the mover has walked 4 m, i.e. 2 s = 120 ticks; the first tick that sees it is tick 121 (+ the timer's tick)
    sounds = log.split(",") if log else []
    names = [s.split("@")[0] for s in sounds]
    times = [float(s.split("@")[1]) for s in sounds]
    check("the alarm played siren, door motor, siren in that order", names == ["alarm_siren", "door_motor", "alarm_siren"], log)
    check("the sounds came 1.5 s and 3 s after the first one",
          len(times) == 3 and abs(times[1] - times[0] - 1.5) < 0.05 and abs(times[2] - times[0] - 3.0) < 0.05, times)
    check("the alarm started about 2 s in", len(times) == 3 and 2.0 <= times[0] <= 2.1, times)
    door = components(saved, "door")
    check("the door was opened by the event and slid all the way up",
          door.get("fps_game.Door", {}).get("open") is True and abs(door["fps_game.Door"]["progress"] - 3.0) < 1e-4, door)
    check("the door's transform followed (y = 3)", abs(door.get("Transform", {}).get("position", [0, 0, 0])[1] - 3.0) < 1e-3, door)
    check("the trigger fired once", components(saved, "trigger").get("fps_game.Trigger", {}).get("fired") is True, components(saved, "trigger"))
    c = stats.get("counters", {})
    check("stats: 'alarm.start' and 'door.open' emitted, 4 timers fired, 3 sounds, 10 handlers (alarm, door, checkpoint, footstep, menu end screen, loaded alarm timers, game start, alarm objective, level exit, player death screen)",
          c.get("game.events_emitted") == 2 and c.get("game.timers_fired") == 4 and c.get("game.sounds") == 3 and c.get("game.handlers") == 10, c)

    # 2. the same game, another data file: the alarm rings once and nothing opens the door
    quiet = {"$type": "fps_game.AlarmSequence", "steps": [{"at": 0.5, "sound": "quiet_beep", "target": "alarm_panel"}]}
    r, saved, stats = run(tmp, "quiet", quiet, 420)
    log = stats.get("run", {}).get("game.sound_log", "")
    check("another alarm.json: one beep and the door stays shut", r.returncode == 0 and log.startswith("quiet_beep@") and "," not in log
          and components(saved, "door").get("fps_game.Door", {}).get("open") is False, (r.stdout + r.stderr)[-500:] + log)

    # 3. no alarm data at all: the trigger fires, nothing else happens, no crash
    r, saved, stats = run(tmp, "none", {"$type": "fps_game.AlarmSequence"}, 300)
    check("an empty alarm sequence: no sounds, no crash", r.returncode == 0 and stats.get("counters", {}).get("game.sounds") == 0,
          (r.stdout + r.stderr)[-500:])

if failures:
    print(f"{len(failures)} check(s) failed")
    sys.exit(1)
print("all door and alarm scenario checks passed")
