#!/usr/bin/env python3
"""The player loads scene files (Task 4.5a): cooker cook -> player --scene / the project's start scene -> stats and a screenshot.

Usage: scene_player.py <stok_player.exe> <stok_cooker.exe> <sandbox project>

Works on a temporary copy of the sandbox project (its scenes/main.scene draws the crate model twice, parent and child, from a camera entity).
"""
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

PLAYER, COOKER, SANDBOX = sys.argv[1], sys.argv[2], Path(sys.argv[3])
failures = []


def check(name, condition, detail=""):
    print(f"{'PASS' if condition else 'FAIL'}: {name}" + (f"  ({detail})" if detail and not condition else ""))
    if not condition:
        failures.append(name)


def run(tmp, project, name, *extra, gpu=True):
    args = [PLAYER, "--headless", "--user-dir", str(tmp / "user"), "--project", str(project), "--frames", "3", "--fixed-dt", "0.016666667",
            "--stats", str(tmp / f"{name}.json"), "--set", "gpu.validation=true", "--set", "render.width=128", "--set", "render.height=96", *extra]
    if gpu:
        args += ["--screenshot", str(tmp / f"{name}.png")]
    result = subprocess.run(args, capture_output=True, text=True, timeout=120)
    stats = tmp / f"{name}.json"
    counters = json.loads(stats.read_text())["counters"] if stats.exists() else {}
    return result, counters


def non_black(png):
    """pixels of a PNG that are not black, using the compare tool's file format knowledge: decode with the standard library only"""
    import struct
    import zlib
    data = png.read_bytes()
    pos, chunks = 8, []
    while pos < len(data):
        length, kind = struct.unpack(">I4s", data[pos:pos + 8])
        chunks.append((kind, data[pos + 8:pos + 8 + length]))
        pos += 12 + length
    width, height, depth, color = struct.unpack(">IIBB", chunks[0][1][:10])
    raw = zlib.decompress(b"".join(c for k, c in chunks if k == b"IDAT"))
    channels = {2: 3, 6: 4}[color]
    stride = width * channels
    rows, prev = [], bytearray(stride)
    index = 0
    for _ in range(height):
        filt = raw[index]
        line = bytearray(raw[index + 1:index + 1 + stride])
        index += 1 + stride
        for i in range(stride):
            a = line[i - channels] if i >= channels else 0
            b = prev[i]
            c = prev[i - channels] if i >= channels else 0
            if filt == 1:
                line[i] = (line[i] + a) & 255
            elif filt == 2:
                line[i] = (line[i] + b) & 255
            elif filt == 3:
                line[i] = (line[i] + (a + b) // 2) & 255
            elif filt == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                line[i] = (line[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        rows.append(line)
        prev = line
    return sum(1 for row in rows for x in range(0, stride, channels) if row[x] or row[x + 1] or row[x + 2])


with tempfile.TemporaryDirectory(prefix="stok_scene_player_") as tmp:
    tmp = Path(tmp)
    project = tmp / "project"
    shutil.copytree(SANDBOX, project, ignore=shutil.ignore_patterns(".cache"))
    scan = subprocess.run([COOKER, "scan", "--project", str(project), "--fix"], capture_output=True, text=True, timeout=120)
    check("scan exits 0", scan.returncode == 0, scan.stderr)
    cook = subprocess.run([COOKER, "cook", "--project", str(project)], capture_output=True, text=True, timeout=120)
    check("cook exits 0", cook.returncode == 0, cook.stdout + cook.stderr)

    # 1. the start scene of the project loads by itself and is drawn from its camera entity
    result, c = run(tmp, project, "start")
    check("start scene: player exits 0", result.returncode == 0, f"exit {result.returncode}: {result.stderr[-600:]}")
    check("start scene: 4 entities loaded, 2 model draws, 1 light", c.get("scene.entities") == 4 and c.get("runtime.extract.draws") == 2
          and c.get("runtime.extract.lights") == 1 and c.get("runtime.renderers") == 2, c)
    check("start scene: the scene file was loaded once", c.get("scene.file.loads") == 1 and c.get("scene.file.entities_loaded") == 4
          and c.get("scene.file.load_failures") == 0, c)
    check("start scene: zero validation errors and warnings, nothing leaked",
          c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0 and c.get("gpu.leaks") == 0, c)
    check("start scene: the transform update ran (4 entities)", c.get("scene.transforms.updated", 0) >= 4, c)
    # scene meshes go through GPU culling and indirect draws, which render.triangles (CPU-recorded draws) does not count
    check("start scene: the model's draws were drawn", c.get("render.gpuCull.visible", 0) > 0,
          {k: v for k, v in c.items() if k.startswith("render.gpuCull") or k == "render.triangles"})
    shot = tmp / "start.png"
    check("start scene: the screenshot shows the crates", shot.exists() and non_black(shot) > 300, shot.exists())

    # 2. --scene loads the file explicitly (a copy elsewhere), and a render.debug_model keeps the start scene out
    other = tmp / "other.scene"
    shutil.copyfile(project / "scenes" / "main.scene", other)
    result, c = run(tmp, project, "explicit", "--scene", str(other))
    check("--scene: player exits 0 and loads the 4 entities", result.returncode == 0 and c.get("scene.entities") == 4, f"{result.returncode} {c}")
    result, c = run(tmp, project, "debug", "--set", "render.test_cube=true")
    check("render.test_cube: the start scene is not loaded", result.returncode == 0 and c.get("scene.file.loads", 0) == 0
          and c.get("scene.entities", 0) == 0, c)

    # 3. without a GPU the entities are loaded all the same
    args = [PLAYER, "--headless", "--user-dir", str(tmp / "user"), "--project", str(project), "--frames", "2", "--scene", str(other),
            "--stats", str(tmp / "nogpu.json")]
    result = subprocess.run(args, capture_output=True, text=True, timeout=60)
    c = json.loads((tmp / "nogpu.json").read_text())["counters"]
    check("no GPU: --scene loads the entities", result.returncode == 0 and c.get("scene.entities") == 4 and c.get("scene.frames") == 2, c)

    # 4. a broken scene exits 1 and says where
    broken = tmp / "broken.scene"
    text = json.loads(other.read_text())
    text["entities"][0]["components"]["Transform"]["position"] = "left"
    broken.write_text(json.dumps(text))
    result, c = run(tmp, project, "broken", "--scene", str(broken))
    log = result.stdout + result.stderr
    check("broken scene: exit code 1", result.returncode == 1, result.returncode)
    check("broken scene: the message names file, entity, component and field",
          "broken.scene" in log and "00000000000000000000000000000001" in log and "component 'Transform'" in log and "field 'position'" in log, log[-800:])
    result, c = run(tmp, project, "missing", "--scene", str(tmp / "nowhere.scene"))
    check("missing scene file: exit code 1 and the file is named", result.returncode == 1 and "nowhere.scene" in result.stdout + result.stderr, result.returncode)

if failures:
    print(f"{len(failures)} check(s) failed")
    sys.exit(1)
print("all scene player checks passed")
