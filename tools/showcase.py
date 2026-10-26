#!/usr/bin/env python3
"""Renders the Phase 11 showcase screenshots (headless, deterministic) into docs/showcase/.

Usage: tools/showcase.py [--player PATH] [--out DIR] [--only NAME[,NAME...]] [--bake] [--list] [--no-crops]

For every feature a pair OFF/ON from the same camera (<feature>_off.png / <feature>_on.png), the four quality presets with SSR and fog switched on
(preset_<level>_1080p.png), and results.json (GPU time of every shot as the player's stats report it; one run each on a machine that is busy: indicative only).
Every shot is its own `stok_player --headless` run with --fixed-dt and a fixed frame count, so the same command gives the same picture.
Each shot uses a temporary copy of scenes/showcase.scene with the camera of the shot (the copies are deleted again).
--bake first bakes the lightmaps of the scene (GPU ray queries needed; the result is committed in projects/showcase).
Never opens a window: every run is --headless. Needs a built player (build/dev/bin/stok_player.exe), see CLAUDE.md.
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PROJECT = ROOT / "projects" / "showcase"
FRAMES = 150          # 2.5 s at the fixed dt: TAA and fog history converged, particles alive, the balls are mid-bounce
FIXED_DT = 1.0 / 60.0

# (feature, view, cvars when OFF, cvars when ON, title)
PAIRS = [
    ("taa", "taa", {"render.taa": "false"}, {"render.taa": "true"}, "TAA"),
    ("fsr", "hero", {"render.scale": "1"}, {"render.scale": "0.67"}, "Render scale 1.0 vs 0.67 (FSR 1 + TAA upscale)"),
    ("gtao", "gtao", {"render.gtao": "false"}, {"render.gtao": "true", "render.gtao.intensity": "3", "render.gtao.radius": "1.5"}, "GTAO"),
    ("ssr", "reflections", {"render.ssr": "false"}, {"render.ssr": "true"}, "Screen-space reflections"),
    ("probes", "reflections", {"render.reflection_probes": "false"}, {"render.reflection_probes": "true"}, "Reflection probes"),
    ("lightmaps", "lightmaps", {"render.lightmaps": "false"}, {"render.lightmaps": "true"}, "Baked lightmaps"),
    ("fog", "hero", {"render.fog": "false"}, {"render.fog": "true"}, "Volumetric fog"),
    ("decals", "decals", {"render.decals": "false"}, {"render.decals": "true"}, "Decals"),
    ("particles", "particles", {"render.particles": "false"}, {"render.particles": "true"}, "GPU particles"),
    ("clustered", "lights", {"render.clustered": "false"}, {"render.clustered": "true"}, "Clustered lights"),
]
# the base of the pairs: preset high, with the opt-in features (SSR, fog) off unless the pair turns them on
BASE = {"render.quality": "high", "render.ssr": "false", "render.fog": "false"}
PRESETS = ["low", "medium", "high", "ultra"]
CROPS = {"taa": (0.50, 0.55, 0.30), "fsr": (0.15, 0.60, 0.30), "gtao": (0.35, 0.60, 0.30)}  # feature: (centre x, centre y, width) of a 3x zoomed crop


def find_player(arg):
    candidates = [Path(arg)] if arg else []
    candidates += [ROOT / "build" / "dev" / "bin" / "stok_player.exe", ROOT / "build" / "release" / "bin" / "stok_player.exe"]
    for c in candidates:
        if c.exists():
            return c
    sys.exit("no stok_player.exe found: build the dev preset first or pass --player")


def run_player(player, args, timeout=600):
    env = dict(os.environ, TRACY_ONLY_LOCALHOST="1")
    result = subprocess.run([str(player), "--headless", *args], capture_output=True, text=True, env=env, timeout=timeout)
    return result


def cook(player):
    """cooks the project's assets with the cooker next to the player (skips what is cooked already)"""
    cooker = player.with_name("stok_cooker.exe")
    r = subprocess.run([str(cooker), "cook", "--project", str(PROJECT)], capture_output=True, text=True, timeout=900)
    if r.returncode != 0:
        print(r.stdout[-3000:], r.stderr[-3000:])
        sys.exit(f"cook failed with exit {r.returncode}")
    print("cook:", (r.stdout.strip().splitlines() or ["ok"])[-1])


def carpet_lights():
    """480 small coloured lights on a grid over the floor: more than the 256 the unclustered shader loops over (render.clustered off shades only 256)"""
    import colorsys
    lights = []
    for i in range(24):
        for j in range(20):
            rgb = colorsys.hsv_to_rgb(((i * 7 + j * 3) % 24) / 24.0, 0.8, 1.0)
            lights.append({"id": "%032x" % (0x7000 + i * 20 + j), "components": {
                "Name": {"value": "Carpet light"},
                "Transform": {"position": [-9.2 + i * 0.8, 0.45, -7.4 + j * 0.8], "rotation": [0, 0, 0, 1], "scale": [1, 1, 1]},
                "Light": {"kind": "Point", "color": [round(c, 3) for c in rgb], "intensity": 2.5, "range": 1.6, "castsShadows": False}}})
    return lights


def shot_scene(view, many_lights=False):
    """a temporary copy of the scene (and its lightmap sidecar) whose camera is the one of `view`"""
    cameras = json.loads((PROJECT / "cameras.json").read_text())
    cam = cameras[view]
    scene = json.loads((PROJECT / "scenes" / "showcase.scene").read_text())
    for entity in scene["entities"]:
        components = entity["components"]
        if "Camera" in components:
            components["Transform"]["position"] = cam["eye"]
            components["Transform"]["rotation"] = cam["rotation"]
            components["Camera"]["fovY"] = cam["fovY"]
    if many_lights:
        scene["entities"] += carpet_lights()
    name = f"_shot_{view}"
    (PROJECT / "scenes" / f"{name}.scene").write_text(json.dumps(scene, indent=2) + "\n")
    sidecar = PROJECT / "scenes" / "showcase.lightmaps.json"
    if sidecar.exists():
        shutil.copyfile(sidecar, PROJECT / "scenes" / f"{name}.lightmaps.json")
    return PROJECT / "scenes" / f"{name}.scene"


def cleanup_scenes():
    for p in (PROJECT / "scenes").glob("_shot_*"):
        p.unlink()


def gpu_ms(stats):
    counters = stats.get("counters", stats)
    for key in ("perf.gpu.p50Us", "perf.gpu.avgUs"):
        if key in counters:
            return round(counters[key] / 1000.0, 3)
    return None


def render(player, out_png, view, cvars, size, user_dir, extra=(), many_lights=False):
    scene = shot_scene(view, many_lights)
    stats_path = Path(user_dir) / "stats.json"
    if stats_path.exists():
        stats_path.unlink()
    args = ["--project", str(PROJECT), "--scene", str(scene), "--user-dir", str(user_dir), "--frames", str(FRAMES), "--fixed-dt", repr(FIXED_DT),
            "--stats", str(stats_path), "--screenshot", str(out_png), "--set", f"render.width={size[0]}", "--set", f"render.height={size[1]}"]
    for k, v in {**BASE, **cvars}.items():
        args += ["--set", f"{k}={v}"]
    args += list(extra)
    started = time.time()
    result = run_player(player, args)
    if result.returncode != 0 or not Path(out_png).exists():
        print(result.stdout[-3000:])
        print(result.stderr[-3000:])
        sys.exit(f"FAIL: shot {out_png.name} (exit {result.returncode})")
    stats = json.loads(stats_path.read_text())
    counters = stats.get("counters", stats)
    errors = counters.get("gpu.validation_errors", counters.get("vulkan.validation.errors", 0))
    print(f"  {out_png.name}: {time.time() - started:.1f} s, validation errors {errors}")
    return stats, errors


def crop(path, spec, scale=3):
    from PIL import Image
    image = Image.open(path)
    w, h = image.size
    cw = int(w * spec[2])
    ch = int(cw * 9 / 16)
    x0 = min(max(int(w * spec[0]) - cw // 2, 0), w - cw)
    y0 = min(max(int(h * spec[1]) - ch // 2, 0), h - ch)
    image.crop((x0, y0, x0 + cw, y0 + ch)).resize((cw * scale, ch * scale), Image.NEAREST).save(path.with_name(path.stem + "_zoom.png"))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--player")
    parser.add_argument("--out", default=str(ROOT / "docs" / "showcase"))
    parser.add_argument("--only", default="")
    parser.add_argument("--bake", action="store_true")
    parser.add_argument("--list", action="store_true")
    parser.add_argument("--no-crops", action="store_true")
    parser.add_argument("--size", default="1280x720")
    args = parser.parse_args()
    names = [p[0] for p in PAIRS] + ["hero"] + [f"preset_{p}" for p in PRESETS]
    if args.list:
        print("\n".join(names))
        return
    only = set(filter(None, args.only.split(",")))
    player = find_player(args.player)
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    size = tuple(int(c) for c in args.size.split("x"))
    user_dir = Path(tempfile.mkdtemp(prefix="showcase_user_"))
    results = {}
    results_path = out / "results.json"
    if results_path.exists():
        results = json.loads(results_path.read_text())
    try:
        cook(player)
        if args.bake:
            print("baking lightmaps")
            r = run_player(player, ["--bake-lightmaps", "--project", str(PROJECT), "--user-dir", str(user_dir), "--set", "lightmap.bake.atlas_size=512",
                                    "--set", "lightmap.bake.samples=256"], timeout=1800)
            print(r.stdout[-1500:], r.stderr[-1500:])
            if r.returncode != 0:
                sys.exit(f"bake failed with exit {r.returncode}")
            cook(player)
        for feature, view, off, on, title in PAIRS:
            if only and feature not in only:
                continue
            print(title)
            for state, cvars in (("off", off), ("on", on)):
                png = out / f"{feature}_{state}.png"
                stats, errors = render(player, png, view, cvars, size, user_dir, ["--set", "render.debug_view=none"], many_lights=feature == "clustered")
                results[f"{feature}_{state}"] = {"gpuMs": gpu_ms(stats), "validationErrors": errors, "cvars": cvars, "view": view}
                if feature in CROPS and not args.no_crops:
                    crop(png, CROPS[feature])
        if not only or "clustered" in only:  # the debug view of the clusters, for the clustered-lights entry
            render(player, out / "clustered_debug.png", "lights", {"render.clustered": "true"}, size, user_dir, ["--set", "render.debug_view=clusters"], many_lights=True)
        if not only or "hero" in only:
            print("hero (everything on)")
            png = out / "hero_1080p.png"
            stats, errors = render(player, png, "hero", {"render.quality": "ultra", "render.ssr": "true", "render.fog": "true"}, (1920, 1080), user_dir)
            results["hero"] = {"gpuMs": gpu_ms(stats), "validationErrors": errors}
        for level in PRESETS:
            if only and f"preset_{level}" not in only:
                continue
            print("preset", level)
            png = out / f"preset_{level}_1080p.png"
            stats, errors = render(player, png, "hero", {"render.quality": level, "render.ssr": "true", "render.fog": "true"}, (1920, 1080), user_dir)
            results[f"preset_{level}"] = {"gpuMs": gpu_ms(stats), "validationErrors": errors}
    finally:
        cleanup_scenes()
        shutil.rmtree(user_dir, ignore_errors=True)
    results_path.write_text(json.dumps(results, indent=2) + "\n")
    bad = {k: v for k, v in results.items() if v.get("validationErrors")}
    print("validation errors:", bad if bad else "none")
    print("wrote", results_path)


if __name__ == "__main__":
    main()
