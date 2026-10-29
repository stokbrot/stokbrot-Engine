#!/usr/bin/env python3
"""End-to-end golden-image check (Task 2.4): player --screenshot -> stok_golden_compare -> committed golden image.

Usage: golden_check.py <stok_player.exe> <stok_golden_compare.exe> <golden folder> [--update NAME.png,NAME.png,...]

--update rewrites the named golden images from this run (only those: the compare-tool checks use the goldens on purpose).

Also decodes the screenshot itself (stdlib only) and checks the exact pixel values, so the test does not depend on the
compare tool alone. The golden image clear_color_64x48.png was made by this player on the RTX 3060 Ti and is checked
by value below: linear (0.5, 0.25, 0.0, 1.0) on an sRGB target is (188, 137, 0, 255).
"""
import json
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

PLAYER, COMPARE, GOLDEN_DIR = sys.argv[1], sys.argv[2], Path(sys.argv[3])
UPDATE = set(sys.argv[sys.argv.index("--update") + 1].split(",")) if "--update" in sys.argv else set()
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
    if len(args) >= 2 and Path(args[1]).name in UPDATE and Path(args[1]).parent == GOLDEN_DIR and Path(args[0]).exists():
        UPDATE.discard(Path(args[1]).name)  # the first comparison is the shot of the golden; later ones check variants against it
        shutil.copyfile(args[0], args[1])
        print(f"updated {args[1]}")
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
    # cold: the double-sided mesh pipeline differs from the mesh one only in the cull mode, so its shaders are already in the cache
    for run, expect_hit in (("cold", 8), ("warm", 22)):
        shot_tri, stats_tri = tri / f"{run}.png", tri / f"{run}.json"
        r = subprocess.run(
            [PLAYER, "--headless", "--user-dir", str(tri / "user"), "--frames", "3", "--screenshot", str(shot_tri),
             "--stats", str(stats_tri), "--set", "gpu.validation=true", "--set", "render.width=128", "--set", "render.height=96",
             "--set", "render.test_triangle=true"], capture_output=True, text=True, timeout=60)
        check(f"triangle ({run} pipeline cache): player exits 0", r.returncode == EXIT_OK, f"exit {r.returncode}: {r.stderr}")
        # tolerance 2: since Task 2.11 the triangle is drawn in an RGBA16F target, whose rounding moves interpolated colours by 1
        r = compare(shot_tri, GOLDEN_DIR / "triangle_128x96.png", "--tolerance", "2")
        check(f"triangle ({run} pipeline cache): matches the golden image", r.returncode == 0, r.stdout + r.stderr)
        c = json.loads(stats_tri.read_text()) if stats_tri.exists() else {}
        c = c.get("counters", c)
        check(f"triangle ({run} pipeline cache): zero validation errors and warnings, nothing leaked",
              c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0 and c.get("gpu.leaks") == 0, c)
        check(f"triangle ({run} pipeline cache): 52 pipelines (6 camera effect compute (Task 13.2b), 3 GTAO compute, light clusters compute, EASU, checker and RCAS, velocity compute x2 and draw x2, TAA resolve and view, Hi-Z copy and downsample, occlusion culling, skinning compute, GPU culling compute, debug lines x2, wireframe, post chain: 4 compute + tonemap, triangle, mesh x2, lit x4, lit EQUAL x2, depth pre-pass x2, shadow, atlas inset, textured, sky, 5 IBL compute), {expect_hit} cache hit(s), 3 draw calls",
              c.get("gpu.pipelines") == 52 and c.get("gpu.pipelines.cacheHits") == expect_hit and c.get("render.drawCalls") == 3,
              {k: v for k, v in c.items() if "pipeline" in k or k == "render.drawCalls"})
    check("the pipeline cache file was written to cache://", (tri / "user" / "cache" / "pipeline_cache.bin").exists())

    # Task 2.7: the indexed cube, vertices pulled from a buffer address after a staging upload (shaders/mesh.slang)
    shot_cube, stats_cube = tmp / "cube.png", tmp / "cube.json"
    r = subprocess.run(
        [PLAYER, "--headless", "--user-dir", str(tmp / "cube_user"), "--frames", "3", "--screenshot", str(shot_cube),
         "--stats", str(stats_cube), "--set", "gpu.validation=true", "--set", "render.width=128", "--set", "render.height=96",
         "--set", "render.test_cube=true", "--set", "render.debug_view=base_color"], capture_output=True, text=True, timeout=60)
    check("cube: player exits 0", r.returncode == EXIT_OK, f"exit {r.returncode}: {r.stderr}")
    r = compare(shot_cube, GOLDEN_DIR / "cube_128x96.png")
    check("cube: matches the golden image", r.returncode == 0, r.stdout + r.stderr)
    c = json.loads(stats_cube.read_text()) if stats_cube.exists() else {}
    c = c.get("counters", c)
    check("cube: zero validation errors and warnings, nothing leaked",
          c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0 and c.get("gpu.leaks") == 0, c)
    check("cube: 5 uploads (263448 bytes: the cube, the two 1x1 fallback textures and the identity grading LUT), 1 mesh, 3 draw calls of 12 triangles, staging freed",
          c.get("gpu.uploads") == 5 and c.get("gpu.upload.bytes") == 263448 and c.get("render.meshes") == 1
          and c.get("render.drawCalls") == 3 and c.get("render.triangles") == 36 and c.get("gpu.memory.staging.count") == 0,
          {k: v for k, v in c.items() if "upload" in k or k.startswith("render.") or "staging" in k})

# Task 2.8: depth buffer, reversed-Z and the camera. Two overlapping cubes from two cameras (drawn in opposite orders) and the axes of the
# coordinate system. Perspective edges may round differently on other GPUs, so a few pixels may differ by a little.
for scene in ("overlap_a", "overlap_b", "convention"):
    shot_scene, stats_scene = tmp / f"{scene}.png", tmp / f"{scene}.json"
    r = subprocess.run(
        [PLAYER, "--headless", "--user-dir", str(tmp / f"{scene}_user"), "--frames", "3", "--screenshot", str(shot_scene),
         "--stats", str(stats_scene), "--set", "gpu.validation=true", "--set", "render.width=128", "--set", "render.height=96",
         "--set", f"render.test_scene={scene}", "--set", "render.debug_view=base_color"], capture_output=True, text=True, timeout=60)
    check(f"{scene}: player exits 0", r.returncode == EXIT_OK, f"exit {r.returncode}: {r.stderr}")
    r = compare(shot_scene, GOLDEN_DIR / f"{scene}_128x96.png", "--tolerance", "8", "--max-diff-fraction", "0.005")
    check(f"{scene}: matches the golden image", r.returncode == 0, r.stdout + r.stderr)
    c = json.loads(stats_scene.read_text()) if stats_scene.exists() else {}
    c = c.get("counters", c)
    check(f"{scene}: zero validation errors and warnings, nothing leaked, depth buffer present",
          c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0 and c.get("gpu.leaks") == 0
          and c.get("render.depthBytes", 0) >= 128 * 96 * 4, c)
    check(f"{scene}: the scene was drawn (meshes and triangles counted)",
          c.get("render.meshes") in (1, 3) and c.get("render.triangles", 0) >= 3 * 24, {k: v for k, v in c.items() if k.startswith("render.")})

# Task 2.9: a repeating checker texture on a ground plane, mipmapped and sampled with the mip-nearest sampler.
# Task 2.10: 8 textures in the bindless array, picked by index (3 frames: 8 quads each).
for scene, textures, quads in (("textured_mips", 1, 3), ("bindless_8", 8, 24)):
    shot_tex, stats_tex = tmp / f"{scene}.png", tmp / f"{scene}.json"
    r = subprocess.run(
        [PLAYER, "--headless", "--user-dir", str(tmp / f"{scene}_user"), "--frames", "3", "--screenshot", str(shot_tex),
         "--stats", str(stats_tex), "--set", "gpu.validation=true", "--set", "render.width=128", "--set", "render.height=96",
         "--set", f"render.test_scene={scene}", "--set", "render.debug_view=base_color"], capture_output=True, text=True, timeout=60)
    check(f"{scene}: player exits 0", r.returncode == EXIT_OK, f"exit {r.returncode}: {r.stderr}")
    r = compare(shot_tex, GOLDEN_DIR / f"{scene}_128x96.png", "--tolerance", "8", "--max-diff-fraction", "0.005")
    check(f"{scene}: matches the golden image", r.returncode == 0, r.stdout + r.stderr)
    c = json.loads(stats_tex.read_text()) if stats_tex.exists() else {}
    c = c.get("counters", c)
    check(f"{scene}: zero validation errors and warnings, nothing leaked, {textures} texture(s) and {quads} quads drawn",
          c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0 and c.get("gpu.leaks") == 0
          and c.get("render.textures") == textures and c.get("render.quads") == quads, {k: v for k, v in c.items() if k.startswith("render.")})

# Task 5.2: the lit PBR view (the default). 7x7 spheres, metal 0..1 across and roughness 0..1 down, lit by the scene's own lights
# (render.lights.shaded counts the lights shaded in the last frame), and sorted alpha blending. The numeric BRDF check is in pbr_tests.
for scene, lights in (("spheres", 6), ("transparent", 0)):
    shot_pbr, stats_pbr = tmp / f"{scene}.png", tmp / f"{scene}.json"
    r = subprocess.run(
        [PLAYER, "--headless", "--user-dir", str(tmp / f"{scene}_user"), "--frames", "3", "--screenshot", str(shot_pbr),
         "--stats", str(stats_pbr), "--set", "gpu.validation=true", "--set", "render.width=256", "--set", "render.height=256",
         "--set", f"render.test_scene={scene}"], capture_output=True, text=True, timeout=60)
    check(f"{scene}: player exits 0", r.returncode == EXIT_OK, f"exit {r.returncode}: {r.stderr}")
    r = compare(shot_pbr, GOLDEN_DIR / f"{scene}_256x256.png", "--tolerance", "8", "--max-diff-fraction", "0.005")
    check(f"{scene}: matches the golden image", r.returncode == 0, r.stdout + r.stderr)
    c = json.loads(stats_pbr.read_text()) if stats_pbr.exists() else {}
    c = c.get("counters", c)
    check(f"{scene}: zero validation errors and warnings, nothing leaked, {lights} lights shaded",
          c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0 and c.get("gpu.leaks") == 0
          and c.get("render.lights.shaded") == lights, {k: v for k, v in c.items() if k.startswith("render.")})
    # Task 5.3: the same image without the depth pre-pass (exactly, no tolerance), and the fragments the lit pass shades with and without it
    counts = {}
    for prepass in ("true", "false"):
        shot_pp, stats_pp = tmp / f"{scene}_prepass_{prepass}.png", tmp / f"{scene}_prepass_{prepass}.json"
        r = subprocess.run(
            [PLAYER, "--headless", "--user-dir", str(tmp / f"{scene}_user"), "--frames", "3", "--screenshot", str(shot_pp),
             "--stats", str(stats_pp), "--set", "gpu.validation=true", "--set", "render.width=256", "--set", "render.height=256",
             "--set", f"render.test_scene={scene}", "--set", f"render.depth_prepass={prepass}", "--set", "render.overdraw=true", "--set", "render.gtao=false"],
            capture_output=True, text=True, timeout=60)
        check(f"{scene}: player exits 0 with render.depth_prepass={prepass}", r.returncode == EXIT_OK, f"exit {r.returncode}: {r.stderr}")
        # GTAO needs the pre-pass, so both runs draw without it (Task 11.7): with and without the pre-pass the picture is the same, and render.gtao=false
        # is the picture from before GTAO (docs/visual_gate/phase11/before_gtao, checked by hand with tolerance 0)
        if prepass == "true":
            reference_pp = shot_pp
        else:
            r = compare(shot_pp, reference_pp, "--tolerance", "0")
            check(f"{scene}: render.depth_prepass=false is pixel-identical to render.depth_prepass=true", r.returncode == 0, r.stdout + r.stderr)
        c = json.loads(stats_pp.read_text()) if stats_pp.exists() else {}
        c = c.get("counters", c)
        counts[prepass] = c.get("render.overdraw.fragments", 0)
        check(f"{scene}: render.depth_prepass={prepass} - validation clean, pre-pass stat {1 if prepass == 'true' else 0}",
              c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0
              and c.get("render.depth_prepass") == (1 if prepass == "true" else 0), {k: v for k, v in c.items() if k.startswith("render.")})
        if prepass == "true" and c.get("gpu.timestamps") == 1:
            check(f"{scene}: gpu.pass.depth_prepass.us is reported", "gpu.pass.depth_prepass.us" in c, sorted(k for k in c if k.startswith("gpu.pass")))
    check(f"{scene}: the pre-pass shades no more fragments than without it ({counts['true']} vs {counts['false']})",
          0 < counts["true"] <= counts["false"], counts)

# Task 5.7: image-based lighting. The spheres lit by the procedural sky (the sky is also the background), and by an equirectangular HDRI
# (skipped when tools/fetch_test_assets.py has not downloaded it). The numeric checks (furnace, BRDF table, irradiance) are in environment_tests.
HDRI = Path(__file__).resolve().parents[2] / "test_assets" / "external" / "hdri" / "venice_sunset_1k.hdr"
for label, environment in (("sky", "sky"), ("hdri", "user://venice_sunset_1k.hdr")):
    name = f"spheres_{label}"
    if label == "hdri" and not HDRI.exists():
        print(f"SKIP: {name}: {HDRI} is missing (python tools/fetch_test_assets.py)")
        continue
    user = tmp / f"{name}_user"
    user.mkdir(exist_ok=True)
    if label == "hdri":
        (user / HDRI.name).write_bytes(HDRI.read_bytes())
    shot_ibl, stats_ibl = tmp / f"{name}.png", tmp / f"{name}.json"
    r = subprocess.run(
        [PLAYER, "--headless", "--user-dir", str(user), "--frames", "3", "--screenshot", str(shot_ibl),
         "--stats", str(stats_ibl), "--set", "gpu.validation=true", "--set", "render.width=256", "--set", "render.height=256",
         "--set", "render.test_scene=spheres", "--set", f"render.environment={environment}"], capture_output=True, text=True, timeout=60)
    check(f"{name}: player exits 0", r.returncode == EXIT_OK, f"exit {r.returncode}: {r.stderr}")
    r = compare(shot_ibl, GOLDEN_DIR / f"{name}_256x256.png", "--tolerance", "8", "--max-diff-fraction", "0.005")
    check(f"{name}: matches the golden image", r.returncode == 0, r.stdout + r.stderr)
    c = json.loads(stats_ibl.read_text()) if stats_ibl.exists() else {}
    c = c.get("counters", c)
    check(f"{name}: validation clean, nothing leaked, maps baked exactly once and active",
          c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0 and c.get("gpu.leaks") == 0
          and c.get("render.ibl.recomputes") == 1 and c.get("render.ibl.active") == 1, {k: v for k, v in c.items() if k.startswith("render.ibl")})

# Task 5.5: cascaded shadow maps. A sun with castsShadows over boxes, spheres and a pole; the shadow pass must have run (4 cascades,
# 14 casters, 56 draws, a gpu.pass.shadow.us entry when timestamps exist) and switching shadows off must change the picture.
shot_sh, stats_sh = tmp / "shadows.png", tmp / "shadows.json"
r = subprocess.run(
    [PLAYER, "--headless", "--user-dir", str(tmp / "shadows_user"), "--frames", "3", "--screenshot", str(shot_sh),
     "--stats", str(stats_sh), "--set", "gpu.validation=true", "--set", "render.width=320", "--set", "render.height=180",
     "--set", "render.test_scene=shadows"], capture_output=True, text=True, timeout=60)
check("shadows: player exits 0", r.returncode == EXIT_OK, f"exit {r.returncode}: {r.stderr}")
r = compare(shot_sh, GOLDEN_DIR / "shadows_320x180.png", "--tolerance", "8", "--max-diff-fraction", "0.005")
check("shadows: matches the golden image", r.returncode == 0, r.stdout + r.stderr)
c = json.loads(stats_sh.read_text()) if stats_sh.exists() else {}
c = c.get("counters", c)
check("shadows: zero validation errors and warnings, nothing leaked, 4 cascades, 14 casters, 56 shadow draws",
      c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0 and c.get("gpu.leaks") == 0
      and c.get("render.shadow.cascades") == 4 and c.get("render.shadow.casters") == 14 and c.get("render.shadow.draws") == 56,
      {k: v for k, v in c.items() if k.startswith("render.shadow")})
if c.get("gpu.timestamps") == 1:
    check("shadows: gpu.pass.shadow.us is reported", "gpu.pass.shadow.us" in c, sorted(k for k in c if k.startswith("gpu.pass")))
shot_off = tmp / "shadows_off.png"
r = subprocess.run(
    [PLAYER, "--headless", "--user-dir", str(tmp / "shadows_user"), "--frames", "3", "--screenshot", str(shot_off),
     "--set", "render.width=320", "--set", "render.height=180", "--set", "render.test_scene=shadows", "--set", "render.shadow=false"],
    capture_output=True, text=True, timeout=60)
check("shadows: player exits 0 with render.shadow=false", r.returncode == EXIT_OK, f"exit {r.returncode}: {r.stderr}")
r = compare(shot_off, GOLDEN_DIR / "shadows_320x180.png", "--tolerance", "8", "--max-diff-fraction", "0.005")
check("shadows: with render.shadow=false the picture differs from the golden", r.returncode != 0, r.stdout + r.stderr)

# Task 7.8c: GPU skinning. A straight and a bent column from one mesh: two deformed copies (2 x 221 vertices, 3 joints each), lit and shadowed.
shot_sk, stats_sk = tmp / "skinned.png", tmp / "skinned.json"
r = subprocess.run(
    [PLAYER, "--headless", "--user-dir", str(tmp / "sk_user"), "--frames", "3", "--screenshot", str(shot_sk), "--stats", str(stats_sk),
     "--set", "gpu.validation=true", "--set", "render.width=320", "--set", "render.height=180", "--set", "render.test_scene=skinned"],
    capture_output=True, text=True, timeout=60)
check("skinned: player exits 0", r.returncode == EXIT_OK, f"exit {r.returncode}: {r.stderr}")
r = compare(shot_sk, GOLDEN_DIR / "skinned_320x180.png", "--tolerance", "8", "--max-diff-fraction", "0.005")
check("skinned: matches the golden image", r.returncode == 0, r.stdout + r.stderr)
c = json.loads(stats_sk.read_text()) if stats_sk.exists() else {}
c = c.get("counters", c)
check("skinned: zero validation errors and warnings, nothing leaked, 2 skinned instances of 221 vertices and 3 joints",
      c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0 and c.get("gpu.leaks") == 0
      and c.get("render.skin.instances") == 2 and c.get("render.skin.vertices") == 442 and c.get("render.skin.joints") == 6,
      {k: v for k, v in c.items() if k.startswith("render.skin")})

# Task 5.9: owners. "viewmodel": an owner-only bar reaches through a wall and is drawn whole by the view-model pass (own field of view, depth
# range in front of the world); without the owner the bar is not drawn at all. "hidden_owner": the owner's own body is not drawn but still casts
# its shadow (3 casters x 4 cascades = 12 shadow draws).
for scene, view_model_draws, shadow_draws in (("viewmodel", 1, 4), ("hidden_owner", 0, 12)):
    shot_ow, stats_ow = tmp / f"{scene}.png", tmp / f"{scene}.json"
    ow_args = ["--set", "render.width=320", "--set", "render.height=180", "--set", f"render.test_scene={scene}"]
    r = subprocess.run(
        [PLAYER, "--headless", "--user-dir", str(tmp / "ow_user"), "--frames", "3", "--screenshot", str(shot_ow), "--stats", str(stats_ow),
         "--set", "gpu.validation=true"] + ow_args, capture_output=True, text=True, timeout=60)
    check(f"{scene}: player exits 0", r.returncode == EXIT_OK, f"exit {r.returncode}: {r.stderr}")
    r = compare(shot_ow, GOLDEN_DIR / f"{scene}_320x180.png", "--tolerance", "8", "--max-diff-fraction", "0.005")
    check(f"{scene}: matches the golden image", r.returncode == 0, r.stdout + r.stderr)
    c = json.loads(stats_ow.read_text()) if stats_ow.exists() else {}
    c = c.get("counters", c)
    check(f"{scene}: zero validation errors and warnings, nothing leaked, {view_model_draws} view-model draw(s), {shadow_draws} shadow draws",
          c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0 and c.get("gpu.leaks") == 0
          and c.get("render.viewmodel.draws") == view_model_draws and c.get("render.shadow.draws") == shadow_draws,
          {k: v for k, v in c.items() if k.startswith("render.viewmodel") or k.startswith("render.shadow.draws")})

# Task 5.10: debug views. One golden per view on the spheres (lit by the sky, so ibl_only shows something), every one without validation messages;
# the views that use the lit shader still run the shadow passes. The cascades colours and the wireframe lines are looked at on the shadows scene by
# the unit tests, the spheres only prove that each view draws and stays the same.
DEBUG_VIEWS = ["normals", "base_color", "roughness", "metallic", "ao", "emissive", "cascades", "shadow_atlas", "overdraw", "light_count",
               "wireframe", "lighting_only", "ibl_only", "depth", "clusters"]
for debug_view in DEBUG_VIEWS:
    shot_dv, stats_dv = tmp / f"debug_{debug_view}.png", tmp / f"debug_{debug_view}.json"
    r = subprocess.run(
        [PLAYER, "--headless", "--user-dir", str(tmp / "debug_user"), "--frames", "3", "--screenshot", str(shot_dv), "--stats", str(stats_dv),
         "--set", "gpu.validation=true", "--set", "render.width=256", "--set", "render.height=256", "--set", "render.test_scene=spheres",
         "--set", "render.environment=sky", "--set", f"render.debug_view={debug_view}"], capture_output=True, text=True, timeout=60)
    check(f"debug view {debug_view}: player exits 0", r.returncode == EXIT_OK, f"exit {r.returncode}: {r.stderr}")
    r = compare(shot_dv, GOLDEN_DIR / f"spheres_debug_{debug_view}_256x256.png", "--tolerance", "8", "--max-diff-fraction", "0.005")
    check(f"debug view {debug_view}: matches the golden image", r.returncode == 0, r.stdout + r.stderr)
    c = json.loads(stats_dv.read_text()) if stats_dv.exists() else {}
    c = c.get("counters", c)
    check(f"debug view {debug_view}: zero validation errors and warnings, nothing leaked",
          c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0 and c.get("gpu.leaks") == 0, {k: v for k, v in c.items() if k.startswith("gpu.v")})
r = subprocess.run([PLAYER, "--headless", "--user-dir", str(tmp / "debug_user"), "--set", "render.debug_view=nonsense"], capture_output=True, text=True, timeout=60)
check("an unknown debug view is a usage error (exit 2) that lists the names", r.returncode == 2 and "light_count" in r.stderr, f"exit {r.returncode}: {r.stderr}")

# Task 5.10: every pass of the frame shows its GPU time. A frame with the sky bake, shadow atlas, depth pre-pass, scene, post chain and the overlay:
# the graph ran N passes and the stats hold N gpu.pass.<name>.us entries.
shot_pt, stats_pt = tmp / "passes.png", tmp / "passes.json"
r = subprocess.run(
    [PLAYER, "--headless", "--user-dir", str(tmp / "debug_user"), "--frames", "3", "--screenshot", str(shot_pt), "--stats", str(stats_pt),
     "--set", "render.width=256", "--set", "render.height=256", "--set", "render.test_scene=local_shadows", "--set", "render.ui=true",
     "--set", "render.environment=sky"], capture_output=True, text=True, timeout=60)
c = json.loads(stats_pt.read_text()) if stats_pt.exists() else {}
c = c.get("counters", c)
passes = sorted(k[len("gpu.pass."):-len(".us")] for k in c if k.startswith("gpu.pass.") and k.endswith(".us") and k != "gpu.pass.total.us")
if c.get("gpu.timestamps") == 1:
    check(f"every pass of the frame has a GPU time ({c.get('render.graph.passes')} passes: {passes})",
          r.returncode == EXIT_OK and len(passes) == c.get("render.graph.passes") and {"shadow_atlas", "depth_prepass", "scene", "post", "tonemap", "ui"} <= set(passes),
          (passes, c.get("render.graph.passes")))
else:
    print("SKIP: this GPU has no timestamps")

# Task 5.6: spot and point light shadows in the atlas. A warm spot and a blue point light over a box, a pillar and a sphere: 2 lights, 7 tiles
# (1 + 6), 28 atlas draws (4 casters x 7), nothing dropped, a gpu.pass.shadow_atlas.us entry when timestamps exist; with the atlas budget at 0 the
# picture must differ, and with render.shadow.atlas_view only the inset corner changes.
shot_ls, stats_ls = tmp / "local_shadows.png", tmp / "local_shadows.json"
ls_args = ["--set", "render.width=320", "--set", "render.height=180", "--set", "render.test_scene=local_shadows"]
r = subprocess.run(
    [PLAYER, "--headless", "--user-dir", str(tmp / "ls_user"), "--frames", "3", "--screenshot", str(shot_ls), "--stats", str(stats_ls),
     "--set", "gpu.validation=true"] + ls_args, capture_output=True, text=True, timeout=60)
check("local_shadows: player exits 0", r.returncode == EXIT_OK, f"exit {r.returncode}: {r.stderr}")
r = compare(shot_ls, GOLDEN_DIR / "local_shadows_320x180.png", "--tolerance", "8", "--max-diff-fraction", "0.005")
check("local_shadows: matches the golden image", r.returncode == 0, r.stdout + r.stderr)
c = json.loads(stats_ls.read_text()) if stats_ls.exists() else {}
c = c.get("counters", c)
check("local_shadows: zero validation errors and warnings, nothing leaked, 2 lights, 7 tiles, 28 draws, none dropped",
      c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0 and c.get("gpu.leaks") == 0
      and c.get("render.shadow.atlas_lights") == 2 and c.get("render.shadow.atlas_tiles") == 7 and c.get("render.shadow.atlas_draws") == 28
      and c.get("render.shadow.atlas_dropped") == 0, {k: v for k, v in c.items() if k.startswith("render.shadow")})
if c.get("gpu.timestamps") == 1:
    check("local_shadows: gpu.pass.shadow_atlas.us is reported", "gpu.pass.shadow_atlas.us" in c, sorted(k for k in c if k.startswith("gpu.pass")))
shot_ls_off = tmp / "local_shadows_off.png"
r = subprocess.run(
    [PLAYER, "--headless", "--user-dir", str(tmp / "ls_user"), "--frames", "3", "--screenshot", str(shot_ls_off)] + ls_args +
    ["--set", "render.shadow.atlas_budget=0"], capture_output=True, text=True, timeout=60)
check("local_shadows: player exits 0 with render.shadow.atlas_budget=0", r.returncode == EXIT_OK, f"exit {r.returncode}: {r.stderr}")
r = compare(shot_ls_off, GOLDEN_DIR / "local_shadows_320x180.png", "--tolerance", "8", "--max-diff-fraction", "0.005")
check("local_shadows: with atlas_budget=0 the picture differs from the golden", r.returncode != 0, r.stdout + r.stderr)
shot_ls_view = tmp / "local_shadows_view.png"
r = subprocess.run(
    [PLAYER, "--headless", "--user-dir", str(tmp / "ls_user"), "--frames", "3", "--screenshot", str(shot_ls_view)] + ls_args +
    ["--set", "render.shadow.atlas_view=true"], capture_output=True, text=True, timeout=60)
check("local_shadows: player exits 0 with render.shadow.atlas_view", r.returncode == EXIT_OK, f"exit {r.returncode}: {r.stderr}")
r = compare(shot_ls_view, GOLDEN_DIR / "local_shadows_320x180.png", "--tolerance", "8", "--max-diff-fraction", "0.005")
check("local_shadows: the atlas inset changes the picture (a 90 x 90 corner)", r.returncode != 0, r.stdout + r.stderr)

# Task 11.4: clustered lights give the same picture as the loop over every light (spheres, local_shadows and many_lights; the fps_game `level` was compared by hand,
# see the 11.4 report), the pass runs once per frame and nothing overflows.
for scene, size in (("spheres", (256, 256)), ("local_shadows", (320, 180)), ("many_lights", (320, 180))):
    shots = {}
    for clustered in ("false", "true"):
        shot_cl, stats_cl = tmp / f"clustered_{scene}_{clustered}.png", tmp / f"clustered_{scene}_{clustered}.json"
        r = subprocess.run(
            [PLAYER, "--headless", "--user-dir", str(tmp / "cl_user"), "--frames", "6", "--screenshot", str(shot_cl), "--stats", str(stats_cl),
             "--set", "gpu.validation=true", "--set", f"render.width={size[0]}", "--set", f"render.height={size[1]}", "--set", f"render.test_scene={scene}",
             "--set", "render.taa=false", "--set", f"render.clustered={clustered}"], capture_output=True, text=True, timeout=60)
        check(f"clustered {scene} {clustered}: player exits 0", r.returncode == EXIT_OK, f"exit {r.returncode}: {r.stderr}")
        shots[clustered] = shot_cl
        c = json.loads(stats_cl.read_text()) if stats_cl.exists() else {}
        c = c.get("counters", c)
        check(f"clustered {scene} {clustered}: zero validation errors, pass active={clustered == 'true'}, no overflow",
              c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0 and c.get("gpu.leaks") == 0
              and c.get("render.clusters.active") == (1 if clustered == "true" else 0) and c.get("render.clusters.overflow", 0) == 0,
              {k: v for k, v in c.items() if k.startswith("render.clusters") or k.startswith("gpu.v")})
    r = compare(shots["true"], shots["false"], "--tolerance", "2", "--max-diff-fraction", "0.0005")
    check(f"clustered {scene}: render.clustered true and false give the same picture", r.returncode == 0, r.stdout + r.stderr)

# Task 11.5: decals (decision 096). The scene `decals` (nine box-projected holes and a splat on a wall, the floor and a pillar) matches its golden and its
# debug view (the number of decals per cluster as a heat map) matches too; render.decals=false draws the plain scene, and a scene without decals is the same
# picture with the cvar on or off (no pass runs, nothing is uploaded).
dc_args = ["--set", "render.width=320", "--set", "render.height=180", "--set", "render.test_scene=decals", "--set", "render.taa=false"]
for variant, extra, golden in (("", [], "decals_320x180.png"), ("debug", ["--set", "render.debug_view=decals"], "decals_debug_320x180.png")):
    shot_dc, stats_dc = tmp / f"decals_{variant}.png", tmp / f"decals_{variant}.json"
    r = subprocess.run(
        [PLAYER, "--headless", "--user-dir", str(tmp / "dc_user"), "--frames", "6", "--screenshot", str(shot_dc), "--stats", str(stats_dc),
         "--set", "gpu.validation=true"] + dc_args + extra, capture_output=True, text=True, timeout=60)
    check(f"decals {variant or 'lit'}: player exits 0", r.returncode == EXIT_OK, f"exit {r.returncode}: {r.stderr}")
    r = compare(shot_dc, GOLDEN_DIR / golden, "--tolerance", "8", "--max-diff-fraction", "0.005")
    check(f"decals {variant or 'lit'}: matches the golden image", r.returncode == 0, r.stdout + r.stderr)
    c = json.loads(stats_dc.read_text()) if stats_dc.exists() else {}
    c = c.get("counters", c)
    check(f"decals {variant or 'lit'}: zero validation errors, 9 decals shaded, none dropped, no overflow",
          c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0 and c.get("gpu.leaks") == 0 and c.get("render.decals.active") == 1
          and c.get("render.decals.count") == 9 and c.get("render.decals.dropped") == 0 and c.get("render.decals.overflow", 0) == 0,
          {k: v for k, v in c.items() if k.startswith("render.decals") or k.startswith("gpu.v")})
shot_dc_off, stats_dc_off = tmp / "decals_off.png", tmp / "decals_off.json"
r = subprocess.run(
    [PLAYER, "--headless", "--user-dir", str(tmp / "dc_user"), "--frames", "6", "--screenshot", str(shot_dc_off), "--stats", str(stats_dc_off)] + dc_args +
    ["--set", "render.decals=false"], capture_output=True, text=True, timeout=60)
check("decals off: player exits 0", r.returncode == EXIT_OK, f"exit {r.returncode}: {r.stderr}")
r = compare(shot_dc_off, GOLDEN_DIR / "decals_320x180.png", "--tolerance", "8", "--max-diff-fraction", "0.005")
check("decals off: the picture differs from the golden", r.returncode != 0, r.stdout + r.stderr)
c = json.loads(stats_dc_off.read_text()) if stats_dc_off.exists() else {}
c = c.get("counters", c)
check("decals off: no decal is shaded", c.get("render.decals.active") == 0 and c.get("render.decals.count") == 0, {k: v for k, v in c.items() if k.startswith("render.decals")})
for scene, size in (("spheres", (256, 256)), ("local_shadows", (320, 180))):
    shots = {}
    for state in ("false", "true"):
        shot_nd = tmp / f"nodecals_{scene}_{state}.png"
        r = subprocess.run(
            [PLAYER, "--headless", "--user-dir", str(tmp / "dc_user"), "--frames", "6", "--screenshot", str(shot_nd), "--set", f"render.width={size[0]}",
             "--set", f"render.height={size[1]}", "--set", f"render.test_scene={scene}", "--set", "render.taa=false", "--set", f"render.decals={state}"],
            capture_output=True, text=True, timeout=60)
        check(f"no decals {scene} {state}: player exits 0", r.returncode == EXIT_OK, f"exit {r.returncode}: {r.stderr}")
        shots[state] = shot_nd
    r = compare(shots["true"], shots["false"], "--tolerance", "0")
    check(f"no decals {scene}: render.decals true and false give the identical picture", r.returncode == 0, r.stdout + r.stderr)

# Task 11.6: GPU particles (decision 097). The scene `particles` (smoke, a burst of sparks, a flame) at --fixed-dt 1/60 for 40 frames matches its golden and
# its debug view (overdraw heat) matches too; the alive count equals the emitter maths; render.particles=false draws the plain scene, and a scene without
# emitters is the identical picture with the cvar on or off (nothing is created).
pt_args = ["--set", "render.width=320", "--set", "render.height=180", "--set", "render.test_scene=particles", "--set", "render.taa=false",
           "--fixed-dt", "0.016666667", "--frames", "40"]
for variant, extra, golden in (("", [], "particles_320x180.png"), ("debug", ["--set", "render.debug_view=particles"], "particles_debug_320x180.png")):
    shot_pt, stats_pt = tmp / f"particles_{variant}.png", tmp / f"particles_{variant}.json"
    r = subprocess.run(
        [PLAYER, "--headless", "--user-dir", str(tmp / "pt_user"), "--screenshot", str(shot_pt), "--stats", str(stats_pt),
         "--set", "gpu.validation=true"] + pt_args + extra, capture_output=True, text=True, timeout=60)
    check(f"particles {variant or 'lit'}: player exits 0", r.returncode == EXIT_OK, f"exit {r.returncode}: {r.stderr}")
    r = compare(shot_pt, GOLDEN_DIR / golden, "--tolerance", "8", "--max-diff-fraction", "0.005")
    check(f"particles {variant or 'lit'}: matches the golden image", r.returncode == 0, r.stdout + r.stderr)
    c = json.loads(stats_pt.read_text()) if stats_pt.exists() else {}
    c = c.get("counters", c)
    check(f"particles {variant or 'lit'}: zero validation errors, alive equals expected, none dropped",
          c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0 and c.get("gpu.leaks") == 0
          and c.get("render.particles.created") == 1 and c.get("render.particles.alive", -1) > 0
          and c.get("render.particles.alive") == c.get("render.particles.expected") and c.get("render.particles.dropped") == 0,
          {k: v for k, v in c.items() if k.startswith("render.particles") or k.startswith("gpu.v")})
shot_pt_off, stats_pt_off = tmp / "particles_off.png", tmp / "particles_off.json"
r = subprocess.run(
    [PLAYER, "--headless", "--user-dir", str(tmp / "pt_user"), "--screenshot", str(shot_pt_off), "--stats", str(stats_pt_off)] + pt_args +
    ["--set", "render.particles=false"], capture_output=True, text=True, timeout=60)
check("particles off: player exits 0", r.returncode == EXIT_OK, f"exit {r.returncode}: {r.stderr}")
r = compare(shot_pt_off, GOLDEN_DIR / "particles_320x180.png", "--tolerance", "8", "--max-diff-fraction", "0.005")
check("particles off: the picture differs from the golden", r.returncode != 0, r.stdout + r.stderr)
c = json.loads(stats_pt_off.read_text()) if stats_pt_off.exists() else {}
c = c.get("counters", c)
check("particles off: nothing is created", c.get("render.particles.created") == 0 and c.get("render.particles.bytes") == 0,
      {k: v for k, v in c.items() if k.startswith("render.particles")})
for scene, size in (("spheres", (256, 256)), ("local_shadows", (320, 180))):
    shots = {}
    for state in ("false", "true"):
        shot_np = tmp / f"noparticles_{scene}_{state}.png"
        r = subprocess.run(
            [PLAYER, "--headless", "--user-dir", str(tmp / "pt_user"), "--frames", "6", "--screenshot", str(shot_np), "--set", f"render.width={size[0]}",
             "--set", f"render.height={size[1]}", "--set", f"render.test_scene={scene}", "--set", "render.taa=false", "--set", f"render.particles={state}"],
            capture_output=True, text=True, timeout=60)
        check(f"no particles {scene} {state}: player exits 0", r.returncode == EXIT_OK, f"exit {r.returncode}: {r.stderr}")
        shots[state] = shot_np
    r = compare(shots["true"], shots["false"], "--tolerance", "0")
    check(f"no particles {scene}: render.particles true and false give the identical picture", r.returncode == 0, r.stdout + r.stderr)

# Task 11.7: GTAO (decision 098). The scene `gtao` (a wall corner, two stacked boxes, a slab on two pillars, open ground) matches its golden and its debug view
# (the occlusion, white = open) matches too; render.gtao=false draws the plain picture and runs no pass.
gt_args = ["--set", "render.width=320", "--set", "render.height=180", "--set", "render.test_scene=gtao", "--set", "render.taa=false"]
for variant, extra, golden in (("", [], "gtao_320x180.png"), ("debug", ["--set", "render.debug_view=gtao"], "gtao_debug_320x180.png")):
    shot_gt, stats_gt = tmp / f"gtao_{variant}.png", tmp / f"gtao_{variant}.json"
    r = subprocess.run(
        [PLAYER, "--headless", "--user-dir", str(tmp / "gt_user"), "--frames", "6", "--screenshot", str(shot_gt), "--stats", str(stats_gt),
         "--set", "gpu.validation=true"] + gt_args + extra, capture_output=True, text=True, timeout=60)
    check(f"gtao {variant or 'lit'}: player exits 0", r.returncode == EXIT_OK, f"exit {r.returncode}: {r.stderr}")
    r = compare(shot_gt, GOLDEN_DIR / golden, "--tolerance", "8", "--max-diff-fraction", "0.005")
    check(f"gtao {variant or 'lit'}: matches the golden image", r.returncode == 0, r.stdout + r.stderr)
    c = json.loads(stats_gt.read_text()) if stats_gt.exists() else {}
    c = c.get("counters", c)
    check(f"gtao {variant or 'lit'}: zero validation errors, the pass ran",
          c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0 and c.get("gpu.leaks") == 0 and c.get("render.gtao.active") == 1,
          {k: v for k, v in c.items() if k.startswith("render.gtao") or k.startswith("gpu.v")})
shot_gt_off, stats_gt_off = tmp / "gtao_off.png", tmp / "gtao_off.json"
r = subprocess.run(
    [PLAYER, "--headless", "--user-dir", str(tmp / "gt_user"), "--frames", "6", "--screenshot", str(shot_gt_off), "--stats", str(stats_gt_off)] + gt_args +
    ["--set", "render.gtao=false"], capture_output=True, text=True, timeout=60)
check("gtao off: player exits 0", r.returncode == EXIT_OK, f"exit {r.returncode}: {r.stderr}")
r = compare(shot_gt_off, GOLDEN_DIR / "gtao_320x180.png", "--tolerance", "8", "--max-diff-fraction", "0.005")
check("gtao off: the picture differs from the golden", r.returncode != 0, r.stdout + r.stderr)
c = json.loads(stats_gt_off.read_text()) if stats_gt_off.exists() else {}
c = c.get("counters", c)
check("gtao off: no pass runs", c.get("render.gtao.active") == 0, {k: v for k, v in c.items() if k.startswith("render.gtao")})

# Task 11.8a: reflection probes (decision 100). The scene `probes` (an open-fronted room with an orange back wall, a blue left wall and three spheres) matches its
# golden and its debug view (what each pixel reflects) matches too; render.reflection_probes=false draws the picture without the probe (the walls are missing from
# the spheres) and bakes nothing.
rp_args = ["--set", "render.width=320", "--set", "render.height=180", "--set", "render.test_scene=probes", "--set", "render.taa=false", "--set", "render.environment=sky"]
for variant, extra, golden in (("lit", ["--set", "render.reflection_probes=true"], "probes_320x180.png"),
                               ("debug", ["--set", "render.debug_view=reflections"], "probes_debug_320x180.png")):
    shot_rp, stats_rp = tmp / f"probes_{variant}.png", tmp / f"probes_{variant}.json"
    r = subprocess.run(
        [PLAYER, "--headless", "--user-dir", str(tmp / "rp_user"), "--frames", "6", "--screenshot", str(shot_rp), "--stats", str(stats_rp),
         "--set", "gpu.validation=true"] + rp_args + extra, capture_output=True, text=True, timeout=60)
    check(f"probes {variant}: player exits 0", r.returncode == EXIT_OK, f"exit {r.returncode}: {r.stderr}")
    r = compare(shot_rp, GOLDEN_DIR / golden, "--tolerance", "8", "--max-diff-fraction", "0.005")
    check(f"probes {variant}: matches the golden image", r.returncode == 0, r.stdout + r.stderr)
    c = json.loads(stats_rp.read_text()) if stats_rp.exists() else {}
    c = c.get("counters", c)
    check(f"probes {variant}: zero validation errors, one probe baked and shaded",
          c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0 and c.get("gpu.leaks") == 0 and c.get("render.reflection_probes.bakes") == 1
          and c.get("render.reflection_probes.inUse") == 1,
          {k: v for k, v in c.items() if k.startswith("render.reflection_probes") or k.startswith("gpu.v")})
shot_rp_off, stats_rp_off = tmp / "probes_off.png", tmp / "probes_off.json"
r = subprocess.run(
    [PLAYER, "--headless", "--user-dir", str(tmp / "rp_user"), "--frames", "6", "--screenshot", str(shot_rp_off), "--stats", str(stats_rp_off)] + rp_args +
    ["--set", "render.reflection_probes=false"], capture_output=True, text=True, timeout=60)
check("probes off: player exits 0", r.returncode == EXIT_OK, f"exit {r.returncode}: {r.stderr}")
r = compare(shot_rp_off, GOLDEN_DIR / "probes_320x180.png", "--tolerance", "8", "--max-diff-fraction", "0.005")
check("probes off: the picture differs from the golden", r.returncode != 0, r.stdout + r.stderr)
c = json.loads(stats_rp_off.read_text()) if stats_rp_off.exists() else {}
c = c.get("counters", c)
check("probes off: nothing baked, nothing created", c.get("render.reflection_probes.bakes") == 0 and c.get("render.reflection_probes.bytes") == 0,
      {k: v for k, v in c.items() if k.startswith("render.reflection_probes")})

# Task 11.8b: screen-space reflections (decision 102). The scene `ssr` (a mirror floor, two boxes and two spheres under the sky) matches its golden and its debug
# view (what was traced) matches too; render.ssr=false draws the picture without the reflections of the objects and creates nothing. With the cvar off the
# existing pictures (the spheres under the sky, the probes) are the ones from before the change at tolerance 0.
ssr_args = ["--set", "render.width=320", "--set", "render.height=180", "--set", "render.test_scene=ssr", "--set", "render.taa=false", "--set", "render.environment=sky"]
for variant, extra, golden in (("lit", ["--set", "render.ssr=true"], "ssr_320x180.png"), ("debug", ["--set", "render.debug_view=ssr"], "ssr_debug_320x180.png")):
    shot_ssr, stats_ssr = tmp / f"ssr_{variant}.png", tmp / f"ssr_{variant}.json"
    r = subprocess.run(
        [PLAYER, "--headless", "--user-dir", str(tmp / "ssr_user"), "--frames", "6", "--screenshot", str(shot_ssr), "--stats", str(stats_ssr),
         "--set", "gpu.validation=true"] + ssr_args + extra, capture_output=True, text=True, timeout=60)
    check(f"ssr {variant}: player exits 0", r.returncode == EXIT_OK, f"exit {r.returncode}: {r.stderr}")
    r = compare(shot_ssr, GOLDEN_DIR / golden, "--tolerance", "8", "--max-diff-fraction", "0.005")
    check(f"ssr {variant}: matches the golden image", r.returncode == 0, r.stdout + r.stderr)
    c = json.loads(stats_ssr.read_text()) if stats_ssr.exists() else {}
    c = c.get("counters", c)
    check(f"ssr {variant}: zero validation errors, the passes ran every frame",
          c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0 and c.get("gpu.leaks") == 0 and c.get("render.ssr.active") == 1
          and c.get("render.ssr.frames") == 6, {k: v for k, v in c.items() if k.startswith("render.ssr") or k.startswith("gpu.v")})
shot_ssr_off, stats_ssr_off = tmp / "ssr_off.png", tmp / "ssr_off.json"
r = subprocess.run(
    [PLAYER, "--headless", "--user-dir", str(tmp / "ssr_user"), "--frames", "6", "--screenshot", str(shot_ssr_off), "--stats", str(stats_ssr_off)] + ssr_args +
    ["--set", "render.ssr=false"], capture_output=True, text=True, timeout=60)
check("ssr off: player exits 0", r.returncode == EXIT_OK, f"exit {r.returncode}: {r.stderr}")
r = compare(shot_ssr_off, GOLDEN_DIR / "ssr_320x180.png", "--tolerance", "8", "--max-diff-fraction", "0.005")
check("ssr off: the picture differs from the golden", r.returncode != 0, r.stdout + r.stderr)
c = json.loads(stats_ssr_off.read_text()) if stats_ssr_off.exists() else {}
c = c.get("counters", c)
check("ssr off: nothing created, no pass ran", c.get("render.ssr.active") == 0 and c.get("render.ssr.bytes") == 0 and c.get("render.ssr.frames") == 0,
      {k: v for k, v in c.items() if k.startswith("render.ssr")})
for label, golden, scene_args, frames in (
        ("spheres_sky", "spheres_sky_256x256.png", ["--set", "render.width=256", "--set", "render.height=256", "--set", "render.test_scene=spheres", "--set", "render.environment=sky"], "3"),
        ("probes", "probes_320x180.png", rp_args + ["--set", "render.reflection_probes=true"], "6")):
    shot_old = tmp / f"ssr_off_{label}.png"
    r = subprocess.run([PLAYER, "--headless", "--user-dir", str(tmp / "ssr_user"), "--frames", frames, "--screenshot", str(shot_old), "--set", "render.ssr=false"] + scene_args,
                       capture_output=True, text=True, timeout=60)
    check(f"ssr off: {label} player exits 0", r.returncode == EXIT_OK, f"exit {r.returncode}: {r.stderr}")
    r = compare(shot_old, GOLDEN_DIR / golden, "--tolerance", "0")
    check(f"ssr off: {label} is the picture from before SSR (tolerance 0)", r.returncode == 0, r.stdout + r.stderr)

# Task 11.9c: lightmaps at runtime (decision 105). The Cornell box `gi_box` is baked (stok_player --bake-lightmaps on a temp copy of the project, tests/gi_box.py),
# then drawn with the lightmaps on (matches its golden; the red wall bleeds onto the white back wall and the floor), with render.lightmaps=false (differs from the
# golden, no atlas bound, nothing created: the environment light as before) and in the `lightmap` debug view (the raw baked value). With the cvar on but no
# baked scene the pictures from before are unchanged at tolerance 0 (gtao and the spheres under the sky; probes and spheres_sky are also checked in the ssr section).
sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
import gi_box  # noqa: E402

lm_project = tmp / "lm_project"
lm_project.mkdir()
gi_box.create(lm_project)
r = subprocess.run([PLAYER, "--headless", "--bake-lightmaps", "--project", str(lm_project), "--user-dir", str(tmp / "lm_user"), "--set", "lightmap.bake.samples=128"],
                   capture_output=True, text=True, timeout=300)
check("lightmaps: gi_box bakes", r.returncode == EXIT_OK and (lm_project / "scenes" / "gi_box.lightmaps.json").exists(), f"exit {r.returncode}: {r.stdout}{r.stderr}")


def lm_region(image, x0, x1, y0, y1):
    width, _, data = image
    total, count = [0, 0, 0], 0
    for y in range(y0, y1):
        for x in range(x0, x1):
            for k in range(3):
                total[k] += data[(y * width + x) * 4 + k]
            count += 1
    return [v / count for v in total]


lm_shots = {}
for variant, extra, golden in (("on", ["--set", "render.lightmaps=true"], "gi_box_lit_480x270.png"), ("off", ["--set", "render.lightmaps=false"], None),
                               ("debug", ["--set", "render.debug_view=lightmap"], "gi_box_lightmap_debug_480x270.png")):
    shot_lm, stats_lm = tmp / f"lightmaps_{variant}.png", tmp / f"lightmaps_{variant}.json"
    r = subprocess.run(
        [PLAYER, "--headless", "--project", str(lm_project), "--user-dir", str(tmp / "lm_user"), "--frames", "5", "--screenshot", str(shot_lm), "--stats", str(stats_lm),
         "--set", "gpu.validation=true", "--set", "render.width=480", "--set", "render.height=270", "--set", "render.taa=false"] + extra,
        capture_output=True, text=True, timeout=60)
    check(f"lightmaps {variant}: player exits 0", r.returncode == EXIT_OK, f"exit {r.returncode}: {r.stderr}")
    lm_shots[variant] = shot_lm
    c = json.loads(stats_lm.read_text()) if stats_lm.exists() else {}
    c = c.get("counters", c)
    lit = variant != "off"
    check(f"lightmaps {variant}: zero validation errors, atlases bound only when on",
          c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0 and c.get("gpu.leaks") == 0
          and c.get("render.lightmaps.active") == (1 if lit else 0) and c.get("render.lightmaps.atlases") == (1 if lit else 0)
          and c.get("render.lightmaps.draws") == (7 if lit else 0), {k: v for k, v in c.items() if k.startswith("render.lightmaps") or k.startswith("gpu.v")})
    if golden is not None:
        r = compare(shot_lm, GOLDEN_DIR / golden, "--tolerance", "8", "--max-diff-fraction", "0.005")
        check(f"lightmaps {variant}: matches the golden image", r.returncode == 0, r.stdout + r.stderr)
r = compare(lm_shots["off"], GOLDEN_DIR / "gi_box_lit_480x270.png", "--tolerance", "8", "--max-diff-fraction", "0.005")
check("lightmaps off: the picture differs from the golden", r.returncode != 0, r.stdout + r.stderr)
lm_on, lm_off = decode_png(lm_shots["on"]), decode_png(lm_shots["off"])
for label, box in (("back wall beside the red wall", (190, 215, 70, 110)), ("floor beside the red wall", (160, 185, 205, 222))):
    on_r, on_g, on_b = lm_region(lm_on, *box)
    off_r, off_g, off_b = lm_region(lm_off, *box)
    on_red, off_red = on_r - (on_g + on_b) / 2, off_r - (off_g + off_b) / 2
    check(f"lightmaps: the {label} is redder with lightmaps on ({on_red:.1f}) than off ({off_red:.1f})", on_red > off_red + 6.0 and on_r > off_r,
          f"on {(on_r, on_g, on_b)}, off {(off_r, off_g, off_b)}")
for label, golden, scene_args, frames in (
        ("gtao", "gtao_320x180.png", gt_args, "6"),
        ("spheres_sky", "spheres_sky_256x256.png", ["--set", "render.width=256", "--set", "render.height=256", "--set", "render.test_scene=spheres", "--set", "render.environment=sky"], "3")):
    shot_old = tmp / f"lm_default_{label}.png"
    r = subprocess.run([PLAYER, "--headless", "--user-dir", str(tmp / "lm_user"), "--frames", frames, "--screenshot", str(shot_old), "--set", "render.lightmaps=true"] + scene_args,
                       capture_output=True, text=True, timeout=60)
    check(f"lightmaps on, none baked: {label} player exits 0", r.returncode == EXIT_OK, f"exit {r.returncode}: {r.stderr}")
    r = compare(shot_old, GOLDEN_DIR / golden, "--tolerance", "0")
    check(f"lightmaps on, none baked: {label} is the picture from before lightmaps (tolerance 0)", r.returncode == 0, r.stdout + r.stderr)

# Task 11.10: volumetric fog (decision 106). The scene `fog` (columns in a row, a sun shining at the camera with cascaded shadows, a box of blue fog on the left)
# with render.fog=true and render.fog.density=0.08 matches its golden and its debug view (the hidden share) matches too; render.fog=false draws the picture without
# fog and creates nothing. With the fog on but a density of 0 and no volumes in the scene, the pictures from before are unchanged at tolerance 0.
fog_args = ["--set", "render.width=320", "--set", "render.height=180", "--set", "render.test_scene=fog", "--set", "render.taa=false", "--set", "render.fog=true",
            "--set", "render.fog.density=0.08"]
for variant, extra, golden in (("lit", [], "fog_320x180.png"), ("debug", ["--set", "render.debug_view=fog"], "fog_debug_320x180.png")):
    shot_fog, stats_fog = tmp / f"fog_{variant}.png", tmp / f"fog_{variant}.json"
    r = subprocess.run(
        [PLAYER, "--headless", "--user-dir", str(tmp / "fog_user"), "--frames", "8", "--screenshot", str(shot_fog), "--stats", str(stats_fog),
         "--set", "gpu.validation=true"] + fog_args + extra, capture_output=True, text=True, timeout=60)
    check(f"fog {variant}: player exits 0", r.returncode == EXIT_OK, f"exit {r.returncode}: {r.stderr}")
    r = compare(shot_fog, GOLDEN_DIR / golden, "--tolerance", "8", "--max-diff-fraction", "0.005")
    check(f"fog {variant}: matches the golden image", r.returncode == 0, r.stdout + r.stderr)
    c = json.loads(stats_fog.read_text()) if stats_fog.exists() else {}
    c = c.get("counters", c)
    check(f"fog {variant}: zero validation errors and warnings, the passes ran every frame",
          c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0 and c.get("gpu.leaks") == 0 and c.get("render.fog.active") == 1
          and c.get("render.fog.frames") == 8 and c.get("render.fog.volumes") == 1, {k: v for k, v in c.items() if k.startswith("render.fog") or k.startswith("gpu.v")})
shot_fog_off, stats_fog_off = tmp / "fog_off.png", tmp / "fog_off.json"
r = subprocess.run(
    [PLAYER, "--headless", "--user-dir", str(tmp / "fog_user"), "--frames", "8", "--screenshot", str(shot_fog_off), "--stats", str(stats_fog_off)] + fog_args +
    ["--set", "render.fog=false"], capture_output=True, text=True, timeout=60)
check("fog off: player exits 0", r.returncode == EXIT_OK, f"exit {r.returncode}: {r.stderr}")
r = compare(shot_fog_off, GOLDEN_DIR / "fog_320x180.png", "--tolerance", "8", "--max-diff-fraction", "0.005")
check("fog off: the picture differs from the golden", r.returncode != 0, r.stdout + r.stderr)
c = json.loads(stats_fog_off.read_text()) if stats_fog_off.exists() else {}
c = c.get("counters", c)
check("fog off: nothing created, no pass ran", c.get("render.fog.active") == 0 and c.get("render.fog.bytes") == 0 and c.get("render.fog.frames") == 0,
      {k: v for k, v in c.items() if k.startswith("render.fog")})
for label, golden, scene_args, frames in (
        ("gtao", "gtao_320x180.png", gt_args, "6"),
        ("spheres_sky", "spheres_sky_256x256.png", ["--set", "render.width=256", "--set", "render.height=256", "--set", "render.test_scene=spheres", "--set", "render.environment=sky"], "3"),
        ("probes", "probes_320x180.png", rp_args + ["--set", "render.reflection_probes=true"], "6")):
    shot_old = tmp / f"fog_zero_{label}.png"
    r = subprocess.run([PLAYER, "--headless", "--user-dir", str(tmp / "fog_user"), "--frames", frames, "--screenshot", str(shot_old), "--set", "render.fog=true",
                        "--set", "render.fog.density=0"] + scene_args, capture_output=True, text=True, timeout=60)
    check(f"fog on, density 0: {label} player exits 0", r.returncode == EXIT_OK, f"exit {r.returncode}: {r.stderr}")
    r = compare(shot_old, GOLDEN_DIR / golden, "--tolerance", "0")
    check(f"fog on, density 0: {label} is the picture from before the fog (tolerance 0)", r.returncode == 0, r.stdout + r.stderr)

# Task 2.12b: the ImGui overlay (themed test window) drawn over the clear colour, through the UNORM view of the sRGB target.
shot_ui, stats_ui = tmp / "ui.png", tmp / "ui.json"
r = subprocess.run(
    [PLAYER, "--headless", "--user-dir", str(tmp / "ui_user"), "--frames", "3", "--screenshot", str(shot_ui), "--stats", str(stats_ui),
     "--set", "gpu.validation=true", "--set", "render.width=320", "--set", "render.height=200", "--set", "render.test_triangle=false",
     "--set", "render.ui=true", "--set", "render.ui_test_window=true"], capture_output=True, text=True, timeout=60)
check("ui: player exits 0", r.returncode == EXIT_OK, f"exit {r.returncode}: {r.stderr}")
r = compare(shot_ui, GOLDEN_DIR / "ui_320x200.png", "--tolerance", "8", "--max-diff-fraction", "0.005")
check("ui: matches the golden image", r.returncode == 0, r.stdout + r.stderr)
c = json.loads(stats_ui.read_text()) if stats_ui.exists() else {}
c = c.get("counters", c)
check("ui: zero validation errors and warnings, nothing leaked, the overlay drew", c.get("gpu.validation.errors") == 0
      and c.get("gpu.validation.warnings") == 0 and c.get("gpu.leaks") == 0 and c.get("render.ui") == 1 and c.get("render.uiDraws", 0) > 0
      and c.get("render.uiVertices", 0) > 100, {k: v for k, v in c.items() if k.startswith("render.")})

r = subprocess.run([PLAYER, "--headless", "--user-dir", str(tmp / "bad_scene_user"), "--frames", "1", "--set", "render.test_scene=nope"],
                   capture_output=True, text=True, timeout=60)
check("an unknown render.test_scene is a usage error (exit 2)", r.returncode == 2 and "nope" in r.stderr, f"exit {r.returncode}: {r.stderr}")

print(f"{len(failures)} failure(s)")
sys.exit(1 if failures else 0)
