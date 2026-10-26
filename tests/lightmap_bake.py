#!/usr/bin/env python3
"""Task 11.9b (decision 104): end-to-end test of `stok_player --bake-lightmaps` on the gi_box Cornell box.

Usage: lightmap_bake.py <stok_player.exe> <stok_cooker.exe> <reference.json> [--update] [--print]

Checks (every bake runs headless with its own --user-dir, in a fresh project folder made by tests/gi_box.py):
  1. bake: exit 0, the stats JSON has lightmaps.bake_ms / texels / rays / atlases, zero Vulkan validation errors, the scene got lightmap indices and
     scale/offsets for the 7 static renderers, the sidecar lists the atlas, the cooked atlas is a BC6H texture of the right size;
  2. physics of the picture: brighter near the light, red and green bleed onto the white surfaces, the energy is in a sane range;
  3. the numbers match the committed reference (tests/golden/gi_box_reference.json) within its tolerance;
  4. the same seed gives bit-identical atlases, another seed differs, but only slightly;
  5. --force-no-ray-query refuses cleanly: exit 4, a message, no file written.
"""
import json
import math
import os
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import gi_box  # noqa: E402

SAMPLES = 128
EXIT_NOT_AVAILABLE = 4
TOLERANCE = 0.15  # relative, on means; other GPUs and drivers trace the same scene with other rounding


def fail(message):
    print("FAIL:", message)
    sys.exit(1)


def check(condition, message):
    if not condition:
        fail(message)
    print("ok:", message)


def bake(player, folder, user, seed=None, extra=(), expect=0):
    folder.mkdir(parents=True, exist_ok=True)
    gi_box.create(folder)
    stats = folder.parent / (folder.name + "_stats.json")
    command = [str(player), "--headless", "--bake-lightmaps", "--project", str(folder), "--user-dir", str(user), "--stats", str(stats),
               "--set", f"lightmap.bake.samples={SAMPLES}"]
    if seed is not None:
        command += ["--set", f"lightmap.bake.seed={seed}"]
    command += list(extra)
    env = dict(os.environ, TRACY_ONLY_LOCALHOST="1")
    result = subprocess.run(command, capture_output=True, text=True, env=env, timeout=300)
    if result.returncode != expect:
        print(result.stdout)
        print(result.stderr)
        fail(f"{' '.join(command)} exited {result.returncode}, expected {expect}")
    return result, json.loads(stats.read_text()) if stats.exists() else None


def counters(stats):
    return stats.get("counters", stats)


def read_hdr(path):
    data = path.read_bytes()
    header_end = data.index(b"\n\n") + 2
    line_end = data.index(b"\n", header_end)
    parts = data[header_end:line_end].split()
    height, width = int(parts[1]), int(parts[3])
    pixels = data[line_end + 1:]
    check(len(pixels) == 4 * width * height, f"{path.name}: {width}x{height} flat RGBE")
    image = []
    for i in range(width * height):
        r, g, b, e = pixels[4 * i:4 * i + 4]
        scale = 0.0 if e == 0 else math.ldexp(1.0, e - 136)
        image.append((r * scale, g * scale, b * scale))
    return width, height, image


def instances(project):
    """name -> (atlas, x0, y0, x1, y1) in texels, from the baked scene"""
    sidecar = json.loads((project / "scenes" / "gi_box.lightmaps.json").read_text())
    atlas = sidecar["atlases"][0]
    scene = json.loads((project / "scenes" / "gi_box.scene").read_text())
    result = {}
    for entity in scene["entities"]:
        renderer = entity["components"].get("MeshRenderer")
        if renderer is None:
            continue
        sx, sy, ox, oy = renderer["lightmapScaleOffset"]
        w, h = atlas["width"], atlas["height"]
        result[entity["components"]["Name"]["value"]] = (renderer["lightmap"], round(ox * w), round(oy * h), round((ox + sx) * w), round((oy + sy) * h))
    return atlas, result


def measure(project):
    atlas, rects = instances(project)
    width, height, image = read_hdr(project / atlas["source"])
    metrics = {}
    for name, (index, x0, y0, x1, y1) in rects.items():
        texels = [image[y * width + x] for y in range(y0, y1) for x in range(x0, x1) if sum(image[y * width + x]) > 0.0]
        if not texels:
            fail(f"{name}: no lit texel in its rectangle")
        mean = [sum(t[c] for t in texels) / len(texels) for c in range(3)]
        lum = [0.2126 * t[0] + 0.7152 * t[1] + 0.0722 * t[2] for t in texels]
        metrics[name] = {"mean": mean, "max": max(lum), "texels": len(texels)}
    return metrics


def smoothness(project):
    """name -> noise measures over the valid texels of the instance rectangle (decision 107): mean and 90th percentile of the relative luminance
    difference of neighbouring texel pairs, and the number of 'dark outliers' (a texel under half of the mean of its valid 8 neighbours)"""
    atlas, rects = instances(project)
    width, height, image = read_hdr(project / atlas["source"])
    lum = [0.2126 * t[0] + 0.7152 * t[1] + 0.0722 * t[2] for t in image]
    result = {}
    for name, (_, x0, y0, x1, y1) in rects.items():
        at = lambda x, y: lum[y * width + x] if x0 <= x < x1 and y0 <= y < y1 else 0.0
        diffs, dark = [], 0
        for y in range(y0, y1):
            for x in range(x0, x1):
                v = at(x, y)
                if v <= 0.0:
                    continue
                for ox, oy in ((1, 0), (0, 1)):
                    w = at(x + ox, y + oy)
                    if w > 0.0:
                        diffs.append(abs(v - w) / (0.5 * (v + w)))
                around = [at(x + dx, y + dy) for dx in (-1, 0, 1) for dy in (-1, 0, 1) if (dx or dy) and at(x + dx, y + dy) > 0.0]
                if len(around) >= 3 and v < 0.5 * sum(around) / len(around):
                    dark += 1
        diffs.sort()
        result[name] = {"mean": sum(diffs) / len(diffs), "p90": diffs[int(0.9 * (len(diffs) - 1))], "dark": dark}
    return result


def area(name):
    if name.endswith("wall") or name in ("Floor", "Ceiling"):
        return 16.0
    sx, sy, sz = {"Tall box": (1.2, 2.4, 1.2), "Short box": (1.2, 1.2, 1.2)}[name]
    return 2.0 * (sx * sy + sy * sz + sx * sz)


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    flags = [a for a in sys.argv[1:] if a.startswith("--")]
    if len(args) != 3:
        sys.exit(__doc__)
    player, cooker, reference_path = Path(args[0]), Path(args[1]), Path(args[2])
    check(cooker.exists(), "stok_cooker is built next to the player")
    work = Path(tempfile.mkdtemp(prefix="stok_lightmap_"))
    try:
        # --- 1. the bake -----------------------------------------------------------------------------------------------------------------------
        project = work / "a" / "gi_box"
        result, stats = bake(player, project, work / "a_user")
        c = counters(stats)
        for key in ("lightmaps.bake_ms", "lightmaps.texels", "lightmaps.rays", "lightmaps.atlases"):
            check(key in c, f"stats has {key} = {c.get(key)}")
        check(c["lightmaps.texels"] > 1000 and c["lightmaps.rays"] > c["lightmaps.texels"] * SAMPLES, "texels and rays are plausible")
        check(c["lightmaps.atlases"] == 1 and c["lightmaps.renderers"] == 7, "7 renderers share 1 atlas")
        check(c.get("gpu.validation.errors") == 0, "zero Vulkan validation errors")
        atlas, rects = instances(project)
        check(len(rects) == 7 and all(r[0] == 0 for r in rects.values()), "all 7 MeshRenderers carry lightmap 0 and a scale/offset")
        for name, (_, x0, y0, x1, y1) in rects.items():
            check(0 <= x0 < x1 <= atlas["width"] and 0 <= y0 < y1 <= atlas["height"], f"{name} rectangle {x0},{y0}..{x1},{y1} lies inside the atlas")
        cooked = project / ".cache" / "cooked" / (atlas["guid"] + ".stok")
        check(cooked.exists(), f"the atlas is cooked ({cooked.name})")
        size = cooked.stat().st_size
        texels = atlas["width"] * atlas["height"]
        check(texels * 1.25 < size < texels * 1.4, f"BC6H size {size} bytes for {atlas['width']}x{atlas['height']}: a full mip chain is 4/3 of the base level (decision 107)")
        check((project / (atlas["source"] + ".meta")).exists(), "the atlas has a .meta with a GUID")

        # --- 2. the picture ----------------------------------------------------------------------------------------------------------------------
        m = measure(project)
        if "--print" in flags:
            print(json.dumps(m, indent=1))
        lum = lambda name: 0.2126 * m[name]["mean"][0] + 0.7152 * m[name]["mean"][1] + 0.0722 * m[name]["mean"][2]
        check(m["Ceiling"]["max"] > m["Floor"]["max"] > 0.0, f"brighter near the light: ceiling peak {m['Ceiling']['max']:.2f} > floor peak {m['Floor']['max']:.2f}")
        direct_floor = gi_box.LIGHT_INTENSITY / (gi_box.LIGHT_POSITION[1] ** 2) / math.pi
        check(direct_floor * 0.9 < m["Floor"]["max"] < direct_floor * 3.0, f"floor peak {m['Floor']['max']:.3f} is the direct light {direct_floor:.3f} plus a bounded indirect part")
        tall, short = m["Tall box"]["mean"], m["Short box"]["mean"]
        red_wall, green_wall = m["Left wall"]["mean"], m["Right wall"]["mean"]
        check(tall[0] / tall[1] > 1.05 and short[0] / short[1] < 0.98 and tall[0] / tall[1] > 1.1 * short[0] / short[1],
              f"colour bleed: the box by the red wall is red (R/G {tall[0] / tall[1]:.2f}), the one by the green wall is green (R/G {short[0] / short[1]:.2f})")
        check(red_wall[0] / red_wall[1] < green_wall[0] / green_wall[1],
              f"colour bleed: the red wall receives less red than the green wall (R/G {red_wall[0] / red_wall[1]:.3f} < {green_wall[0] / green_wall[1]:.3f})")
        floor = m["Floor"]["mean"]
        check(0.8 < floor[0] / floor[1] < 1.35 and 0.8 < floor[2] / floor[1] < 1.35, "the floor stays near neutral")
        flux = math.pi * sum(area(n) * (m[n]["mean"][0] + m[n]["mean"][1] + m[n]["mean"][2]) / 3.0 for n in m)
        power = 4.0 * math.pi * gi_box.LIGHT_INTENSITY
        check(0.5 * power < flux < 5.0 * power, f"energy sanity: absorbed + reflected flux {flux:.0f} against the light's {power:.0f}")

        # --- 2b. no noise, no leaks (decision 107). Before the fix the short box had a mean neighbour difference of 0.112 and a 90th percentile of 0.238,
        # the back wall 80 dark outliers on its seam texels (rays that fell through the floor plane), the right wall 27.
        s = smoothness(project)
        if "--print" in flags:
            print(json.dumps(s, indent=1))
        check(s["Short box"]["mean"] < 0.08 and s["Short box"]["p90"] < 0.15,
              f"short box: neighbouring texels differ by {s['Short box']['mean']:.3f} on average, {s['Short box']['p90']:.3f} at the 90th percentile")
        check(s["Tall box"]["mean"] < 0.11, f"tall box: neighbouring texels differ by {s['Tall box']['mean']:.3f} on average")
        for wall in ("Back wall", "Left wall", "Right wall"):
            check(s[wall]["dark"] == 0 and s[wall]["mean"] < 0.1, f"{wall}: no dark outlier texel ({s[wall]['dark']}), neighbour difference {s[wall]['mean']:.3f}")

        # --- 3. the reference ----------------------------------------------------------------------------------------------------------------
        summary = {name: {"mean": [round(v, 4) for v in m[name]["mean"]], "max": round(m[name]["max"], 4)} for name in sorted(m)}
        if "--update" in flags:
            reference_path.write_text(json.dumps({"samples": SAMPLES, "tolerance": TOLERANCE, "instances": summary}, indent=2) + "\n")
            print("reference written:", reference_path)
        reference = json.loads(reference_path.read_text())
        tolerance = reference["tolerance"]
        for name, expected in reference["instances"].items():
            for channel in range(3):
                got, want = m[name]["mean"][channel], expected["mean"][channel]
                check(abs(got - want) <= tolerance * want + 0.01, f"{name} mean[{channel}] {got:.4f} matches the reference {want:.4f}")
            check(abs(m[name]["max"] - expected["max"]) <= 2 * tolerance * expected["max"] + 0.01, f"{name} peak {m[name]['max']:.4f} matches the reference {expected['max']:.4f}")

        # --- 4. determinism ----------------------------------------------------------------------------------------------------------------
        second = work / "b" / "gi_box"
        bake(player, second, work / "b_user")
        a_bytes = (project / atlas["source"]).read_bytes()
        check(a_bytes == (second / atlas["source"]).read_bytes(), "the same seed gives a bit-identical atlas")
        check((project / ".cache" / "cooked" / (atlas["guid"] + ".stok")).read_bytes() == (second / ".cache" / "cooked" / (atlas["guid"] + ".stok")).read_bytes(),
              "... and a bit-identical cooked BC6H asset")
        third = work / "c" / "gi_box"
        bake(player, third, work / "c_user", seed=4242)
        other = (third / atlas["source"]).read_bytes()
        check(other != a_bytes, "another seed gives a different atlas")
        n = measure(third)
        for name in m:
            check(abs(lum_of(n[name]) - lum_of(m[name])) <= 0.1 * lum_of(m[name]) + 0.01, f"{name}: another seed moves the mean luminance by under 10 percent")

        # --- 5. the refusal ------------------------------------------------------------------------------------------------------------------
        refused = work / "d" / "gi_box"
        result, stats = bake(player, refused, work / "d_user", extra=["--force-no-ray-query"], expect=EXIT_NOT_AVAILABLE)
        check("ray query" in result.stderr, "the refusal says why: " + result.stderr.strip().splitlines()[-1])
        check(stats is not None and counters(stats).get("gpu.validation.errors") == 0, "the refusal wrote a stats file, zero validation errors")
        check(not (refused / "assets" / "lightmaps").exists() and not (refused / "scenes" / "gi_box.lightmaps.json").exists(), "the refusal wrote no lightmap file")
        fresh = work / "e" / "gi_box"
        gi_box.create(fresh)
        check((refused / "scenes" / "gi_box.scene").read_text() == (fresh / "scenes" / "gi_box.scene").read_text(), "the refusal left the scene alone")
        print("lightmap_bake: all checks passed")
    finally:
        shutil.rmtree(work, ignore_errors=True)


def lum_of(entry):
    return 0.2126 * entry["mean"][0] + 0.7152 * entry["mean"][1] + 0.0722 * entry["mean"][2]


if __name__ == "__main__":
    main()
