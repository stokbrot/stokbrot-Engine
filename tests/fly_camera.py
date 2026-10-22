#!/usr/bin/env python3
"""Fly camera (Task 3.9) driven by scripted input: the player moves the test scene's camera, with exact distances thanks to --fixed-dt.

Usage: fly_camera.py <stok_player.exe>

Every run draws the `convention` test scene (camera at 3 2.5 4.5 looking at 0.5 0.6 0.5) headless with --fixed-dt 0.1, so a key held for
N frames moves the camera exactly N x 0.1 s x speed. The stats file reports the camera in millimetres and milliradians.
"""
import json
import math
import subprocess
import sys
import tempfile
from pathlib import Path

PLAYER = sys.argv[1]
START_MM = (3000, 2500, 4500)
failures = []


def check(name, condition, detail=""):
    print(f"{'PASS' if condition else 'FAIL'}: {name}" + (f"  ({detail})" if detail and not condition else ""))
    if not condition:
        failures.append(name)


def run(tmp, name, events, frames=12, *extra):
    args = [PLAYER, "--headless", "--user-dir", str(tmp / "user"), "--frames", str(frames), "--fixed-dt", "0.1",
            "--screenshot", str(tmp / f"{name}.png"), "--stats", str(tmp / f"{name}.json"), "--set", "gpu.validation=true",
            "--set", "render.width=64", "--set", "render.height=48", "--set", "render.test_scene=convention", "--set", "render.debug_view=base_color", *extra]
    if events is not None:
        (tmp / f"{name}_input.json").write_text(json.dumps({"events": events}))
        args += ["--input-script", str(tmp / f"{name}_input.json")]
    result = subprocess.run(args, capture_output=True, text=True, timeout=120)
    check(f"{name}: player exits 0", result.returncode == 0, f"exit {result.returncode}: {result.stderr[-400:]}")
    c = json.loads((tmp / f"{name}.json").read_text())["counters"]
    check(f"{name}: zero validation errors and warnings", c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0, c)
    return c


def position(c):
    return tuple(c[f"camera.position_mm.{axis}"] for axis in "xyz")


def distance(a, b):
    return math.dist(a, b)


def held(key, frames, *more):
    """key (and more keys) down at frame 0, up at frame `frames`: held during exactly `frames` camera updates"""
    keys = (key, *more)
    return [{"frame": 0, "type": "key_down", "key": k} for k in keys] + [{"frame": frames, "type": "key_up", "key": k} for k in keys]


with tempfile.TemporaryDirectory(prefix="stok_fly_camera_") as tmp:
    tmp = Path(tmp)

    still = run(tmp, "still", None)
    check("no input: the camera stays where the scene put it", position(still) == START_MM and still["camera.fly.moved_frames"] == 0, position(still))
    yaw0, pitch0 = still["camera.yaw_mrad"], still["camera.pitch_mrad"]

    forward = run(tmp, "forward", held("W", 10))
    moved = distance(position(forward), START_MM)
    check("W for 10 frames of 0.1 s at 3 m/s moves 3 m", abs(moved - 3000) <= 3, f"{moved:.1f} mm")
    check("W moves towards the target (closer to 0.5 0.6 0.5)", distance(position(forward), (500, 600, 500)) < distance(START_MM, (500, 600, 500)))
    check("the view direction did not change", (forward["camera.yaw_mrad"], forward["camera.pitch_mrad"]) == (yaw0, pitch0))
    check("moved frames counted (10)", forward["camera.fly.moved_frames"] == 10, forward["camera.fly.moved_frames"])
    check("the picture changed", (tmp / "still.png").read_bytes() != (tmp / "forward.png").read_bytes())

    back = run(tmp, "back", held("S", 10))
    check("S moves the same distance the other way",
          all(abs((b - s) + (f - s)) <= 3 for b, f, s in zip(position(back), position(forward), START_MM)), (position(back), position(forward)))

    fast = run(tmp, "fast", held("W", 5, "LeftShift"))
    check("LeftShift is 4x: 5 frames move 6 m", abs(distance(position(fast), START_MM) - 6000) <= 3, distance(position(fast), START_MM))

    up = run(tmp, "up", held("E", 10))
    check("E moves straight up 3 m", position(up) == (3000, 5500, 4500), position(up))

    strafe = run(tmp, "strafe", held("D", 10))
    dy = position(strafe)[1] - START_MM[1]
    check("D strafes 3 m and keeps the height", abs(distance(position(strafe), START_MM) - 3000) <= 3 and dy == 0, position(strafe))

    diagonal = run(tmp, "diagonal", held("W", 10, "D"))
    check("W+D together are not faster (3 m)", abs(distance(position(diagonal), START_MM) - 3000) <= 3, distance(position(diagonal), START_MM))

    wheel = run(tmp, "wheel", [{"frame": 0, "type": "mouse_wheel", "dy": 1}] + held("W", 10))
    check("one wheel notch makes it 1.25x faster (3.75 m)", abs(distance(position(wheel), START_MM) - 3750) <= 3, distance(position(wheel), START_MM))

    look = run(tmp, "look", [{"frame": 0, "type": "mouse_down", "button": "Right"},
                             {"frame": 1, "type": "mouse_move", "dx": 100, "dy": -50},
                             {"frame": 2, "type": "mouse_up", "button": "Right"}], 4)
    check("right button + mouse: 100 counts right turn 300 mrad right", look["camera.yaw_mrad"] - yaw0 == 300, look["camera.yaw_mrad"] - yaw0)
    check("50 counts up look 150 mrad up", look["camera.pitch_mrad"] - pitch0 == 150, look["camera.pitch_mrad"] - pitch0)
    check("looking does not move the camera", position(look) == START_MM, position(look))

    hover = run(tmp, "hover", [{"frame": 1, "type": "mouse_move", "dx": 100, "dy": -50}], 4)
    check("the mouse without the right button does nothing", hover["camera.fly.moved_frames"] == 0 and position(hover) == START_MM)

    pitch = run(tmp, "pitch", [{"frame": 0, "type": "mouse_down", "button": "Right"}, {"frame": 1, "type": "mouse_move", "dy": -100000}], 3)
    check("pitch stops just short of straight up (1550 mrad)", pitch["camera.pitch_mrad"] == 1550, pitch["camera.pitch_mrad"])

    slow = run(tmp, "slow_cvar", held("W", 10), 12, "--set", "camera.fly_speed=1.5")
    check("camera.fly_speed=1.5 halves the distance", abs(distance(position(slow), START_MM) - 1500) <= 3, distance(position(slow), START_MM))

print(f"{len(failures)} failure(s)")
sys.exit(1 if failures else 0)
