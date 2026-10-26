#!/usr/bin/env python3
"""The fps_game menus (Task 9.6): the main menu and the settings menu (reached by a scripted click) rendered headless at 640x360 and compared with goldens.

Usage: menu_golden.py <stok_player.exe> <stok_golden_compare.exe> <fps_game project> <golden folder> <work folder> [--update]
"""
import json
import shutil
import subprocess
import sys
from pathlib import Path

PLAYER, COMPARE = sys.argv[1], sys.argv[2]
PROJECT, GOLDEN_DIR, WORK = Path(sys.argv[3]), Path(sys.argv[4]), Path(sys.argv[5])
UPDATE = "--update" in sys.argv
SIZE = (640, 360)
failures = []


def check(name, condition, detail=""):
    print(f"{'PASS' if condition else 'FAIL'}: {name}" + (f"  ({detail})" if detail and not condition else ""))
    if not condition:
        failures.append(name)


if WORK.exists():
    shutil.rmtree(WORK)
WORK.mkdir(parents=True)
(WORK / "empty.scene").write_text(json.dumps({"format": "stok.scene", "version": 1, "entities": []}))  # the goldens show the UI over an empty world, not the level (Task 9.10)

CLICK_SETTINGS = [{"frame": 3, "type": "mouse_move", "dx": 0, "dy": 0, "x": 5, "y": 5},  # away from every button: no hover colour in the golden
                  {"frame": 5, "type": "mouse_move", "dx": 0, "dy": 0, "x": 640, "y": 428},
                  {"frame": 6, "type": "mouse_down", "button": "Left"}, {"frame": 7, "type": "mouse_up", "button": "Left"},
                  {"frame": 9, "type": "mouse_move", "dx": 0, "dy": 0, "x": 5, "y": 5}]
# Task 11.11: the Quality row of the Graphics block (high -> ultra -> low); the preset applies at once: render scale 0.67, TAA off
CLICK_QUALITY = CLICK_SETTINGS[:4] + [{"frame": 11, "type": "mouse_move", "dx": 0, "dy": 0, "x": 1000, "y": 474}, {"frame": 12, "type": "mouse_down", "button": "Left"},
                                      {"frame": 13, "type": "mouse_up", "button": "Left"}, {"frame": 15, "type": "mouse_down", "button": "Left"},
                                      {"frame": 16, "type": "mouse_up", "button": "Left"}, {"frame": 18, "type": "mouse_move", "dx": 0, "dy": 0, "x": 5, "y": 5}]
SHOTS = [("menu_main", None, 6), ("menu_settings", CLICK_SETTINGS, 16), ("menu_graphics_low", CLICK_QUALITY, 30)]
for name, events, frames in SHOTS:
    shot, stats_path = WORK / f"{name}.png", WORK / f"{name}.json"
    cmd = [PLAYER, "--headless", "--headless-vulkan", "--user-dir", str(WORK / "user"), "--project", str(PROJECT), "--scene", str(WORK / "empty.scene"), "--frames", str(frames), "--fixed-dt",
           repr(1.0 / 60.0), "--screenshot", str(shot), "--stats", str(stats_path), "--set", "gpu.validation=true", "--set", "game.start_menu=true",
           "--set", f"render.width={SIZE[0]}", "--set", f"render.height={SIZE[1]}"]
    if events:
        script = WORK / f"{name}_input.json"
        script.write_text(json.dumps({"events": events}))
        cmd += ["--input-script", str(script)]
    run = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
    check(f"{name}: player exits 0", run.returncode == 0, f"exit {run.returncode}: {(run.stdout + run.stderr)[-600:]}")
    c = json.loads(stats_path.read_text()).get("counters", {}) if stats_path.exists() else {}
    check(f"{name}: one document shown, nothing failed", c.get("ui.shown") >= 1 and c.get("ui.failures") == 0 and c.get("ui.missingElements") == 0,
          {k: v for k, v in c.items() if k.startswith("ui.")})
    check(f"{name}: zero validation errors and warnings", c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0,
          (c.get("gpu.validation.errors"), c.get("gpu.validation.warnings")))
    if name == "menu_graphics_low":
        check(f"{name}: the preset low applied live (render scale 0.67, TAA off)", 640 <= c.get("render.scale.permille", 1000) <= 700 and c.get("render.taa.active") == 0,
              (c.get("render.scale.permille"), c.get("render.taa.active")))
    golden = GOLDEN_DIR / f"{name}_{SIZE[0]}x{SIZE[1]}.png"
    if UPDATE:
        shutil.copyfile(shot, golden)
        print(f"updated {golden}")
        continue
    result = subprocess.run([COMPARE, str(shot), str(golden), "--tolerance", "10", "--max-diff-fraction", "0.002", "--diff", str(WORK / f"{name}_diff.png")],
                            capture_output=True, text=True, timeout=60)
    check(f"{name}: matches the golden image", result.returncode == 0, result.stdout + result.stderr)

print(f"{len(failures)} failure(s)")
sys.exit(1 if failures else 0)
