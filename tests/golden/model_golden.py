#!/usr/bin/env python3
"""Golden images of cooked models (Task 3.3b): cooker cook -> player --set render.debug_model=<guid> -> compare tool.

Usage: model_golden.py <stok_player.exe> <stok_cooker.exe> <stok_golden_compare.exe> <sandbox project> <test_assets/models> <golden folder> [--update]

Works on a temporary copy of the sandbox project. With --update the screenshots replace the committed goldens (review them by eye first).
"""
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

PLAYER, COOKER, COMPARE = sys.argv[1], sys.argv[2], sys.argv[3]
SANDBOX, MODELS, GOLDEN_DIR = Path(sys.argv[4]), Path(sys.argv[5]), Path(sys.argv[6])
UPDATE = "--update" in sys.argv
failures = []

# (name, model file, camera position, camera target, render.model_materials, views). The first two models are shot with the debug palette
# (Task 3.3b) in the base colour view and the normals view; the cut-out model (Task 3.5) is shot with its cooked materials from the front
# (ring over the blue backdrop) and from behind (the double-sided ring is still drawn, the single-sided backdrop is culled).
CASES = [
    ("box", "box.gltf", "2 1.5 3", "0 0 0", 0, ("base_color", "normals")),
    ("multi_node", "multi_node.gltf", "8 5 9", "0 1.5 -1", 0, ("base_color", "normals")),
    ("cutout_front", "cutout.glb", "0 0 4", "0 0 0", 1, ("base_color",)),
    ("cutout_back", "cutout.glb", "0 0 -4", "0 0 0", 1, ("base_color",)),
]
SIZE = (192, 144)


def check(name, condition, detail=""):
    print(f"{'PASS' if condition else 'FAIL'}: {name}" + (f"  ({detail})" if detail and not condition else ""))
    if not condition:
        failures.append(name)


with tempfile.TemporaryDirectory(prefix="stok_model_golden_") as tmp:
    tmp = Path(tmp)
    project = tmp / "project"
    # the sandbox's own models are left out: the goldens show only the test models copied in below
    skip = lambda folder, names: [n for n in names if n == ".cache" or (n == "models" and Path(folder).name == "assets")]
    shutil.copytree(SANDBOX, project, ignore=skip)
    shutil.copytree(MODELS, project / "assets" / "models")
    scan = subprocess.run([COOKER, "scan", "--project", str(project), "--fix"], capture_output=True, text=True, timeout=120)
    check("scan --fix exits 0", scan.returncode == 0, scan.stderr)
    guids = {Path(a["path"]).name: a["guid"] for a in json.loads(scan.stdout)["assets"]}
    cook = subprocess.run([COOKER, "cook", "--project", str(project)], capture_output=True, text=True, timeout=120)
    check("cook exits 0", cook.returncode == 0, cook.stdout + cook.stderr)

    for stem, model, position, target, materials, views in CASES:
        for view in views:
            name = f"{stem}_{'base' if view == 'base_color' else 'normals'}_{SIZE[0]}x{SIZE[1]}"
            shot, stats_path = tmp / f"{name}.png", tmp / f"{name}.json"
            player = subprocess.run(
                [PLAYER, "--headless", "--user-dir", str(tmp / "user"), "--project", str(project), "--frames", "3",
                 "--screenshot", str(shot), "--stats", str(stats_path), "--set", "gpu.validation=true",
                 "--set", f"render.width={SIZE[0]}", "--set", f"render.height={SIZE[1]}",
                 "--set", f"render.debug_model={guids[model]}", "--set", f"render.debug_view={view}", "--set", f"render.model_materials={materials}",
                 "--set", f"render.camera_position={position}", "--set", f"render.camera_target={target}"],
                capture_output=True, text=True, timeout=60)
            check(f"{name}: player exits 0", player.returncode == 0, f"exit {player.returncode}: {player.stderr}")
            stats = json.loads(stats_path.read_text()) if stats_path.exists() else {}
            c = stats.get("counters", stats)
            check(f"{name}: zero validation errors and warnings, nothing leaked, triangles drawn",
                  c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0 and c.get("gpu.leaks") == 0
                  and c.get("render.meshes") == (2 if materials == 1 else 1)  # the asset manager adds its fallback cube
                  and c.get("render.triangles", 0) > 0
                  and c.get("asset.materials.loaded", 0) == (2 if stem.startswith("cutout") else 0)
                  and c.get("asset.materials.missing", 0) == 0, c)
            golden = GOLDEN_DIR / f"{name}.png"
            if UPDATE:
                shutil.copyfile(shot, golden)
                print(f"updated {golden}")
                continue
            result = subprocess.run([COMPARE, str(shot), str(golden), "--tolerance", "8", "--max-diff-fraction", "0.005"],
                                    capture_output=True, text=True, timeout=60)
            check(f"{name}: matches the golden image", result.returncode == 0, result.stdout + result.stderr)

    # a model that was never cooked fails with a message, not a crash
    bad = subprocess.run([PLAYER, "--headless", "--user-dir", str(tmp / "user"), "--project", str(project), "--frames", "1", "--screenshot", str(tmp / "bad.png"),
                          "--set", "render.debug_model=" + "0" * 31 + "1"], capture_output=True, text=True, timeout=60)
    check("an uncooked debug model exits 1 and names the problem", bad.returncode == 1 and "debug model" in bad.stderr,
          f"exit {bad.returncode}: {bad.stderr}")

print(f"{len(failures)} failure(s)")
sys.exit(1 if failures else 0)
