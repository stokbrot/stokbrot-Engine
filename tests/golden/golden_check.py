#!/usr/bin/env python3
"""End-to-end golden-image check (Task 2.4): player --screenshot -> stok_golden_compare -> committed golden image.

Usage: golden_check.py <stok_player.exe> <stok_golden_compare.exe> <golden folder>

Also decodes the screenshot itself (stdlib only) and checks the exact pixel values, so the test does not depend on the
compare tool alone. The golden image clear_color_64x48.png was made by this player on the RTX 3060 Ti and is checked
by value below: linear (0.5, 0.25, 0.0, 1.0) on an sRGB target is (188, 137, 0, 255).
"""
import json
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

PLAYER, COMPARE, GOLDEN_DIR = sys.argv[1], sys.argv[2], Path(sys.argv[3])
EXIT_OK, EXIT_RUNTIME_FAILURE = 0, 1
failures = []


def check(name, condition, detail=""):
    print(f"{'PASS' if condition else 'FAIL'}: {name}" + (f"  ({detail})" if detail and not condition else ""))
    if not condition:
        failures.append(name)


def decode_png(path):
    """8-bit RGBA, non-interlaced PNG -> (width, height, bytes)."""
    data = Path(path).read_bytes()
    assert data[:8] == b"\x89PNG\r\n\x1a\n", "not a PNG"
    pos, idat, width, height = 8, b"", 0, 0
    while pos < len(data):
        length, kind = struct.unpack(">I4s", data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + length]
        if kind == b"IHDR":
            width, height, depth, color, _, _, interlace = struct.unpack(">IIBBBBB", body)
            assert (depth, color, interlace) == (8, 6, 0), f"unexpected PNG format {(depth, color, interlace)}"
        elif kind == b"IDAT":
            idat += body
        pos += 12 + length
    raw = zlib.decompress(idat)
    stride, out, prev = width * 4, bytearray(), bytearray(width * 4)
    for y in range(height):
        row = bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        filt = raw[y * (stride + 1)]
        for i in range(stride):
            a = row[i - 4] if i >= 4 else 0
            b = prev[i]
            c = prev[i - 4] if i >= 4 else 0
            if filt == 1:
                row[i] = (row[i] + a) & 255
            elif filt == 2:
                row[i] = (row[i] + b) & 255
            elif filt == 3:
                row[i] = (row[i] + (a + b) // 2) & 255
            elif filt == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                row[i] = (row[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        out += row
        prev = row
    return width, height, bytes(out)


def shoot(path, stats, size, color, frames=3):
    return subprocess.run(
        [PLAYER, "--headless", "--user-dir", str(path.parent / "user"), "--frames", str(frames), "--screenshot", str(path),
         "--stats", str(stats), "--set", "gpu.validation=true", "--set", f"render.width={size[0]}",
         "--set", f"render.height={size[1]}", "--set", f"render.clear_color={color}"],
        capture_output=True, text=True, timeout=60)


def compare(*args):
    return subprocess.run([COMPARE, *map(str, args)], capture_output=True, text=True, timeout=60)


with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    shot, stats_path = tmp / "shot.png", tmp / "stats.json"

    r = shoot(shot, stats_path, (64, 48), "0.5 0.25 0 1")
    check("player --screenshot exits 0", r.returncode == EXIT_OK, f"exit {r.returncode}: {r.stderr}")
    check("the PNG exists", shot.exists())
    if shot.exists():
        w, h, pixels = decode_png(shot)
        check("PNG is 64x48", (w, h) == (64, 48), (w, h))
        wrong = [i for i in range(0, len(pixels), 4) if pixels[i:i + 4] != bytes((188, 137, 0, 255))]
        check("every pixel is (188, 137, 0, 255)", not wrong, f"{len(wrong)} wrong, first {pixels[:4].hex()}")
    stats = json.loads(stats_path.read_text()) if stats_path.exists() else {}
    c = stats.get("counters", stats)
    check("stats: zero validation errors and warnings",
          c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0, c)
    check("stats: renderer entries (frames, size, captures)",
          c.get("render.frames") == 3 and c.get("render.width") == 64 and c.get("render.height") == 48
          and c.get("render.captures") == 1, {k: v for k, v in c.items() if k.startswith("render.")})
    check("stats: nothing leaked", c.get("gpu.leaks") == 0, c.get("gpu.leaks"))

    golden = GOLDEN_DIR / "clear_color_64x48.png"
    r = compare(shot, golden)
    check("compare tool: screenshot matches the golden image", r.returncode == 0, r.stdout + r.stderr)

    # a different colour must fail, name the problem, and leave a diff image
    other = tmp / "other.png"
    shoot(other, tmp / "s2.json", (64, 48), "0.5 0.25 0.01 1")
    diff = tmp / "diff.png"
    r = compare(other, golden, "--diff", diff)
    check("compare tool: a different colour is a mismatch (exit 1)", r.returncode == 1 and "MISMATCH" in r.stdout, r.stdout + r.stderr)
    check("compare tool: --diff wrote a PNG", diff.exists())
    if diff.exists():
        _, _, d = decode_png(diff)
        check("diff image is solid red where the images differ", d[:4] == bytes((255, 0, 0, 255)), d[:4].hex())
    r = compare(other, golden, "--tolerance", "40")
    check("compare tool: --tolerance accepts a small colour difference", r.returncode == 0, r.stdout + r.stderr)
    r = compare(other, golden, "--max-diff-fraction", "1")
    check("compare tool: --max-diff-fraction 1 accepts anything of the same size", r.returncode == 0, r.stdout + r.stderr)

    # a different size is a mismatch, whatever the tolerance
    small = tmp / "small.png"
    shoot(small, tmp / "s3.json", (32, 32), "0.5 0.25 0 1")
    r = compare(small, golden, "--tolerance", "255", "--max-diff-fraction", "1")
    check("compare tool: different sizes mismatch", r.returncode == 1 and "sizes differ" in r.stdout, r.stdout + r.stderr)

    # problems are exit 2, not a mismatch
    r = compare(tmp / "missing.png", golden)
    check("compare tool: a missing file is exit 2", r.returncode == 2 and "missing.png" in r.stderr, r.stdout + r.stderr)
    r = compare(shot)
    check("compare tool: one argument is a usage error (exit 2)", r.returncode == 2, r.stdout + r.stderr)
    r = compare(shot, golden, "--tolerance", "300")
    check("compare tool: --tolerance 300 is a usage error (exit 2)", r.returncode == 2, r.stdout + r.stderr)

    # player failure modes
    r = subprocess.run([PLAYER, "--headless", "--user-dir", str(tmp / "u"), "--frames", "0", "--screenshot", str(tmp / "none.png")],
                       capture_output=True, text=True, timeout=60)
    check("--screenshot with 0 frames fails (exit 1) and writes nothing",
          r.returncode == EXIT_RUNTIME_FAILURE and not (tmp / "none.png").exists(), f"exit {r.returncode}: {r.stderr}")
    r = shoot(tmp / "bad.png", tmp / "s4.json", (64, 48), "2 0 0")
    check("a bad render.clear_color is a usage error (exit 2)", r.returncode == 2, f"exit {r.returncode}: {r.stderr}")

    # Task 2.6: the hard-coded triangle (shaders/triangle.slang) against its golden image, on a cold and then a warm pipeline cache
    tri = tmp / "tri"
    tri.mkdir()
    for run, expect_hit in (("cold", 0), ("warm", 2)):
        shot_tri, stats_tri = tri / f"{run}.png", tri / f"{run}.json"
        r = subprocess.run(
            [PLAYER, "--headless", "--user-dir", str(tri / "user"), "--frames", "3", "--screenshot", str(shot_tri),
             "--stats", str(stats_tri), "--set", "gpu.validation=true", "--set", "render.width=128", "--set", "render.height=96",
             "--set", "render.test_triangle=true"], capture_output=True, text=True, timeout=60)
        check(f"triangle ({run} pipeline cache): player exits 0", r.returncode == EXIT_OK, f"exit {r.returncode}: {r.stderr}")
        r = compare(shot_tri, GOLDEN_DIR / "triangle_128x96.png")
        check(f"triangle ({run} pipeline cache): matches the golden image", r.returncode == 0, r.stdout + r.stderr)
        c = json.loads(stats_tri.read_text()) if stats_tri.exists() else {}
        c = c.get("counters", c)
        check(f"triangle ({run} pipeline cache): zero validation errors and warnings, nothing leaked",
              c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0 and c.get("gpu.leaks") == 0, c)
        check(f"triangle ({run} pipeline cache): 2 pipelines (triangle, mesh), {expect_hit} cache hit(s), 3 draw calls",
              c.get("gpu.pipelines") == 2 and c.get("gpu.pipelines.cacheHits") == expect_hit and c.get("render.drawCalls") == 3,
              {k: v for k, v in c.items() if "pipeline" in k or k == "render.drawCalls"})
    check("the pipeline cache file was written to cache://", (tri / "user" / "cache" / "pipeline_cache.bin").exists())

    # Task 2.7: the indexed cube, vertices pulled from a buffer address after a staging upload (shaders/mesh.slang)
    shot_cube, stats_cube = tmp / "cube.png", tmp / "cube.json"
    r = subprocess.run(
        [PLAYER, "--headless", "--user-dir", str(tmp / "cube_user"), "--frames", "3", "--screenshot", str(shot_cube),
         "--stats", str(stats_cube), "--set", "gpu.validation=true", "--set", "render.width=128", "--set", "render.height=96",
         "--set", "render.test_cube=true"], capture_output=True, text=True, timeout=60)
    check("cube: player exits 0", r.returncode == EXIT_OK, f"exit {r.returncode}: {r.stderr}")
    r = compare(shot_cube, GOLDEN_DIR / "cube_128x96.png")
    check("cube: matches the golden image", r.returncode == 0, r.stdout + r.stderr)
    c = json.loads(stats_cube.read_text()) if stats_cube.exists() else {}
    c = c.get("counters", c)
    check("cube: zero validation errors and warnings, nothing leaked",
          c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0 and c.get("gpu.leaks") == 0, c)
    check("cube: 2 uploads (720 bytes), 1 mesh, 3 draw calls of 12 triangles, staging freed",
          c.get("gpu.uploads") == 2 and c.get("gpu.upload.bytes") == 720 and c.get("render.meshes") == 1
          and c.get("render.drawCalls") == 3 and c.get("render.triangles") == 36 and c.get("gpu.memory.staging.count") == 0,
          {k: v for k, v in c.items() if "upload" in k or k.startswith("render.") or "staging" in k})

print(f"{len(failures)} failure(s)")
sys.exit(1 if failures else 0)
