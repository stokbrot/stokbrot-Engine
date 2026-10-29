#!/usr/bin/env python3
"""Phase 11 golden images (advanced visuals, decision 091): one shot per feature, rendered headless by the player and compared with
stok_golden_compare against tests/golden/<name>.png. Every case also requires zero validation messages and no leaks, and checks the feature's
own stats.

Usage: visuals_golden.py <stok_player.exe> <stok_golden_compare.exe> <golden folder> [--update]

--update rewrites the golden images from this run (look at them before committing).
"""
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

PLAYER, COMPARE, GOLDEN_DIR = sys.argv[1], sys.argv[2], Path(sys.argv[3])
UPDATE = "--update" in sys.argv[4:]
failures = []


def check(name, condition, detail=""):
    print(("PASS: " if condition else "FAIL: ") + name + ("" if condition else f"  ({detail})"))
    if not condition:
        failures.append(name)


def shoot(tmp, name, frames, settings):
    """Renders `frames` frames with the --set values in `settings`; returns (exit code, stderr, counters)."""
    shot, stats = tmp / f"{name}.png", tmp / f"{name}.json"
    command = [PLAYER, "--headless", "--user-dir", str(tmp / f"{name}_user"), "--frames", str(frames), "--fixed-dt", str(1 / 60),
               "--screenshot", str(shot), "--stats", str(stats), "--set", "gpu.validation=true"]
    for key, value in settings.items():
        command += ["--set", f"{key}={value}"]
    r = subprocess.run(command, capture_output=True, text=True, timeout=120)
    counters = {}
    if stats.exists():
        data = json.loads(stats.read_text())
        counters = data.get("counters", data)
    return shot, r, counters


def golden_case(tmp, name, frames, settings, stat_check, stat_text, tolerance=8, fraction=0.005):
    shot, r, c = shoot(tmp, name, frames, settings)
    check(f"{name}: player exits 0", r.returncode == 0, f"exit {r.returncode}: {r.stderr[-2000:]}")
    golden = GOLDEN_DIR / f"{name}.png"
    if UPDATE and shot.exists():
        shutil.copyfile(shot, golden)
        print(f"updated {golden}")
    result = subprocess.run([COMPARE, str(shot), str(golden), "--tolerance", str(tolerance), "--max-diff-fraction", str(fraction)],
                            capture_output=True, text=True, timeout=60)
    check(f"{name}: matches the golden image", result.returncode == 0, result.stdout + result.stderr)
    check(f"{name}: zero validation errors and warnings, nothing leaked, {stat_text}",
          c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0 and c.get("gpu.leaks") == 0 and stat_check(c),
          {k: v for k, v in c.items() if k.startswith("render.") or k.startswith("gpu.validation")})
    return c


with tempfile.TemporaryDirectory() as tmp_name:
    tmp = Path(tmp_name)

    # Task 11.1: the motion vectors of test scene `motion` (the camera turned left, one box moved right): grey-pink camera motion everywhere, the
    # moving box stands out
    golden_case(tmp, "motion_velocity_320x180", 3,
                {"render.width": 320, "render.height": 180, "render.test_scene": "motion", "render.debug_view": "velocity"},
                lambda c: c.get("render.motion.active") == 1 and c.get("render.motion.objects") == 1,
                "motion vectors on, one moving draw")

    # Task 11.2: TAA on test scene `taa` (thin poles, slats, stripes) after 32 frames with a fixed frame time, and its rejection view on `motion`
    golden_case(tmp, "taa_320x180", 32,
                {"render.width": 320, "render.height": 180, "render.test_scene": "taa", "render.taa": "true"},
                lambda c: c.get("render.taa.active") == 1 and c.get("render.taa.frames") == 32 and c.get("render.taa.resets") == 1,
                "TAA on, 32 frames, one reset")
    golden_case(tmp, "taa_rejection_320x180", 8,
                {"render.width": 320, "render.height": 180, "render.test_scene": "motion", "render.taa": "true",
                 "render.debug_view": "taa_rejection"},
                lambda c: c.get("render.taa.active") == 1, "TAA rejection view")

    # Task 11.3: render scale 0.67 (the scene renders at 215x121 and is upscaled): TAA does the upscaling, EASU does it without TAA, and the
    # render_scale view shows a checker of the internal pixels
    golden_case(tmp, "taa_scale067_320x180", 32,
                {"render.width": 320, "render.height": 180, "render.test_scene": "taa", "render.taa": "true", "render.scale": "0.67"},
                lambda c: c.get("render.taa.active") == 1 and c.get("render.scale.internalWidth") == 214 and c.get("render.fsr.rcas") == 1,
                "TAA upscales from 0.67")
    golden_case(tmp, "easu_scale067_320x180", 4,
                {"render.width": 320, "render.height": 180, "render.test_scene": "taa", "render.taa": "false", "render.scale": "0.67"},
                lambda c: c.get("render.fsr.easu") == 1 and c.get("render.fsr.rcas") == 1, "EASU upscales from 0.67")
    golden_case(tmp, "render_scale_view_320x180", 2,
                {"render.width": 320, "render.height": 180, "render.test_scene": "taa", "render.scale": "0.67", "render.debug_view": "render_scale"},
                lambda c: c.get("render.scale.internalWidth") == 214, "render_scale checker view")

    # Task 13.2b: depth of field (85 mm f/1 focused 13 m away) and motion blur (camera and one box moved since the last frame), and the
    # same scenes with both effects off, which must not draw any camera-effect pass
    golden_case(tmp, "dof_320x180", 4,
                {"render.width": 320, "render.height": 180, "render.test_scene": "dof", "render.dof": "true"},
                lambda c: c.get("render.dof.active") == 1 and c.get("render.dof.frames") == 4, "depth of field on")
    golden_case(tmp, "motion_blur_320x180", 4,
                {"render.width": 320, "render.height": 180, "render.test_scene": "motion_blur", "render.motion_blur": "true"},
                lambda c: c.get("render.motion_blur.active") == 1 and c.get("render.motion_blur.frames") == 4, "motion blur on")
    golden_case(tmp, "dof_off_320x180", 4,
                {"render.width": 320, "render.height": 180, "render.test_scene": "dof"},
                lambda c: c.get("render.dof.active") == 0 and c.get("render.motion_blur.active") == 0, "both effects off")

print(f"{len(failures)} failure(s)")
sys.exit(1 if failures else 0)
