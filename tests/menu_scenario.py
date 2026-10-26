#!/usr/bin/env python3
"""The menus of fps_game (Task 9.6): a scripted mouse clicks through the main menu into the settings menu, raises the mouse sensitivity, rebinds Jump
to G and quits from the main menu. The settings are saved to the user dir (user.cfg and input.json); a second run with the same user dir reads them
back. At the default ui.scale a headless window is 1280x720, so the mouse coordinates are the authored 1280x720 pixels of project://ui/settings.rml.

Usage: menu_scenario.py <stok_player.exe> <fps_game project> <work folder>
"""
import json
import shutil
import subprocess
import sys
from pathlib import Path

PLAYER, PROJECT, WORK = sys.argv[1], Path(sys.argv[2]), Path(sys.argv[3])
failures = []


def check(name, condition, detail=""):
    print(f"{'PASS' if condition else 'FAIL'}: {name}" + (f"  ({detail})" if detail and not condition else ""))
    if not condition:
        failures.append(name)


if WORK.exists():
    shutil.rmtree(WORK)
WORK.mkdir(parents=True)
user = WORK / "user"


def run(name, frames, events=None, extra=()):
    stats = WORK / f"{name}.json"
    cmd = [PLAYER, "--headless", "--headless-vulkan", "--project", str(PROJECT), "--user-dir", str(user), "--frames", str(frames), "--fixed-dt",
           repr(1.0 / 60.0), "--stats", str(stats), "--set", "game.start_menu=true", "--set", "render.width=1280", "--set", "render.height=720",
           "--set", "gpu.validation=true", *extra]
    if events is not None:
        script = WORK / f"{name}_input.json"
        script.write_text(json.dumps({"events": events}))
        cmd += ["--input-script", str(script)]
    result = subprocess.run(cmd, capture_output=True, text=True, timeout=180)
    counters = json.loads(stats.read_text()) if stats.exists() else {}
    return result, counters


def click(frame, x, y):
    return [{"frame": frame, "type": "mouse_move", "dx": 0, "dy": 0, "x": x, "y": y},
            {"frame": frame + 2, "type": "mouse_down", "button": "Left"},
            {"frame": frame + 3, "type": "mouse_up", "button": "Left"}]


events = []
events += click(5, 640, 428)    # main menu: Settings
events += click(12, 580, 120)   # sensitivity +
events += click(18, 580, 120)   # sensitivity +
events += click(24, 1000, 120)  # rebind Jump
events += [{"frame": 30, "type": "key_down", "key": "G"}, {"frame": 31, "type": "key_up", "key": "G"}]
events += click(36, 270, 626)   # Back (left column, below the audio rows)
events += click(44, 640, 494)   # main menu: Quit

result, stats = run("run1", 200, events)
c = stats.get("counters", {})
run_values = stats.get("run", {})
check("run 1 exits 0 before its 200 frames (Quit closes the player)", result.returncode == 0 and stats.get("frames", 200) < 200,
      f"exit {result.returncode}, frames {stats.get('frames')}: {(result.stdout + result.stderr)[-500:]}")
check("the menu documents were clicked (ui.events)", c.get("ui.events", 0) >= 6, c.get("ui.events"))
check("one key was rebound", c.get("input.rebinds") == 1, c.get("input.rebinds"))
check("settings were saved on Back and on Quit", c.get("menu.saves", 0) >= 2, c.get("menu.saves"))
check("zero validation errors", c.get("gpu.validation.errors") == 0, c.get("gpu.validation.errors"))
cfg = user / "user.cfg"
check("user.cfg holds the sensitivity", cfg.exists() and "input.mouse_sensitivity" in cfg.read_text(), cfg.read_text() if cfg.exists() else "missing")
bindings = user / "input.json"
saved = json.loads(bindings.read_text()) if bindings.exists() else {}
check("input.json holds Jump = G", saved.get("bindings", {}).get("Jump", {}).get("key") == "G", saved)

result, stats = run("run2", 10)
c = stats.get("counters", {})
run_values = stats.get("run", {})
check("run 2 exits 0", result.returncode == 0, (result.stdout + result.stderr)[-500:])
sensitivity = run_values.get("cvar.input.mouse_sensitivity")
check("run 2 reads the sensitivity back (1.2)", sensitivity is not None and abs(float(sensitivity) - 1.2) < 1e-6, sensitivity)
check("run 2 starts without rebind errors and with the saved binding file read", c.get("input.rebinds", 0) == 0 and bindings.exists(), c)

print(f"{len(failures)} failure(s)")
sys.exit(1 if failures else 0)
