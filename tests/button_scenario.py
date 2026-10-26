#!/usr/bin/env python3
"""Scenario test of the Button component (docs/TUTORIAL_DOOR.md): the real player with the fps_game module, deterministic with --fixed-dt, headless.

A stationary "player" stands 1 m from a Button (radius 2) that targets the Door named "door". A scripted press of E (the Interact action) must emit
the button's event once: the door opens and eases (y = closedY + openHeight * smoothstep(progress / openHeight)), the sound plays, the popup is
shown (UI calls rise) and hidden again after `seconds` (the timer fires). `once` stops a second press, a player out of range does nothing.
The text itself cannot be read back without a window: the game only counts UI calls headless, so it is checked through them.

Usage: button_scenario.py <stok_player.exe> <fps_game module (.dll)> <fps_game project folder>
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


def scene(player_x=0.0, once=True, seconds=1.0):
    return {"format": "stok.scene", "version": 1, "entities": [
        entity(1, "player", [player_x, 1, 0]),
        entity(2, "button", [1, 1, 0], **{"fps_game.Button": {"radius": 2.0, "event": "door.open", "target": "door", "message": "Door opened",
                                                                "prompt": "Press E to use", "seconds": seconds, "once": once}}),
        entity(3, "door", [0, 1.5, 3], **{"fps_game.Door": {"closedY": 1.5, "openHeight": 3.0, "speed": 2.0}}),
    ]}


def components(saved, name):
    for e in json.loads(saved.read_text())["entities"]:
        if e["components"].get("Name", {}).get("value") == name:
            return e["components"]
    return {}


def presses(*frames):
    events = []
    for f in frames:
        events += [{"frame": f, "type": "key_down", "key": "E"}, {"frame": f + 1, "type": "key_up", "key": "E"}]
    return events


def smoothstep(x):
    return x * x * (3.0 - 2.0 * x)


with tempfile.TemporaryDirectory(prefix="stok_button_") as tmp:
    tmp = Path(tmp)
    (tmp / "bin").mkdir()
    for f in PLAYER.parent.glob("*.dll"):
        if f.name != MODULE.name:
            shutil.copy2(f, tmp / "bin" / f.name)
    shutil.copy2(PLAYER, tmp / "bin" / PLAYER.name)
    shutil.copy2(MODULE, tmp / "bin" / MODULE.name)
    counter = [0]

    def run(events, frames, **scene_args):
        counter[0] += 1
        tag = f"r{counter[0]}"
        project = tmp / f"project_{tag}"
        shutil.copytree(GAME_PROJECT, project, ignore=shutil.ignore_patterns("code", ".cache"))
        (project / "scenes" / "level.scene").write_text(json.dumps(scene(**scene_args)))
        script = tmp / f"{tag}_input.json"
        script.write_text(json.dumps({"version": 1, "events": events}))
        saved, stats = tmp / f"{tag}.scene", tmp / f"{tag}.json"
        r = subprocess.run([str(tmp / "bin" / PLAYER.name), "--headless", "--project", str(project), "--user-dir", str(tmp / f"user_{tag}"),
                            "--scene", str(project / "scenes" / "level.scene"), "--frames", str(frames), "--fixed-dt", repr(TICK),
                            "--input-script", str(script), "--save-scene", str(saved), "--stats", str(stats)],
                           capture_output=True, text=True, timeout=120)
        st = json.loads(stats.read_text()) if stats.exists() else {}
        return r, st, components(saved, "button").get("fps_game.Button", {}), components(saved, "door") if saved.exists() else {}

    # 0. baseline: nobody presses E
    r, base, button, door = run([], 200)
    check("no press: the player runs, nothing happens", r.returncode == 0 and button.get("presses") == 0
          and door.get("fps_game.Door", {}).get("open") is False and base.get("counters", {}).get("game.events_emitted") == 0, (r.stdout + r.stderr)[-500:])

    # 1. one press at frame 10, popup for 1 s, run 200 frames (3.3 s): the door is fully open, the popup timer has fired
    r, st, button, door = run(presses(10), 200)
    c = st.get("counters", {})
    d = door.get("fps_game.Door", {})
    check("E next to the button: used once", r.returncode == 0 and button.get("presses") == 1, button)
    check("the event reached the door: open and slid all the way up", d.get("open") is True and abs(d.get("progress", 0) - 3.0) < 1e-4, d)
    check("the door ended at closedY + openHeight", abs(door.get("Transform", {}).get("position", [0, 0, 0])[1] - 4.5) < 1e-3, door)
    check("one event emitted, one sound (door_motor), the popup hide timer fired",
          c.get("game.events_emitted") == 1 and c.get("game.sounds") == 1 and c.get("game.timers_fired") == 1
          and st.get("run", {}).get("game.sound_log", "").startswith("door_motor@"), c)
    check("the UI was driven: popup text set, shown and hidden, prompt hidden (4 more UI calls than without a press)", c.get("game.ui_calls", 0) == base["counters"].get("game.ui_calls", 0) + 4,
          [c.get("game.ui_calls"), base["counters"].get("game.ui_calls")])
    check("no errors in the log", c.get("log.errors") == 0 and c.get("log.critical") == 0, c)

    # 2. stop while the door is on its way: progress between 0 and 3, y follows smoothstep of it
    r, st, button, door = run(presses(10), 40)
    d = door.get("fps_game.Door", {})
    y = door.get("Transform", {}).get("position", [0, 0, 0])[1]
    check("mid-way the door is between shut and open", 0.1 < d.get("progress", 0) < 2.9, d)
    check("easing: y = closedY + openHeight * smoothstep(progress / openHeight)", abs(y - (1.5 + 3.0 * smoothstep(d.get("progress", 0) / 3.0))) < 1e-3, [y, d])
    check("easing differs from linear mid-way", abs(y - (1.5 + d.get("progress", 0))) > 0.05, [y, d])

    # 3. once: a second press does nothing; not once: it counts again
    r, st, button, door = run(presses(10, 30), 120)
    check("once: the second press is ignored", button.get("presses") == 1 and st["counters"].get("game.events_emitted") == 1, [button, st["counters"]])
    r, st, button, door = run(presses(10, 30), 120, once=False)
    check("not once: the second press works too", button.get("presses") == 2 and st["counters"].get("game.events_emitted") == 2, [button, st["counters"]])

    # 4. out of range: E does nothing
    r, st, button, door = run(presses(10), 120, player_x=-5.0)
    check("player out of range: E does nothing", button.get("presses") == 0 and door.get("fps_game.Door", {}).get("open") is False
          and st["counters"].get("game.events_emitted") == 0, [button, door])

if failures:
    print(f"{len(failures)} check(s) failed")
    sys.exit(1)
print("all button scenario checks passed")
