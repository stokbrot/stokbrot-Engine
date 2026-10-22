#!/usr/bin/env python3
"""Sponza end to end (Task 3.8): cook the third-party scene, load it through the asset manager, compare fixed-camera shots to goldens.

Usage: sponza_golden.py <stok_player.exe> <stok_cooker.exe> <stok_golden_compare.exe> <sandbox project> <test_assets/external/sponza>
                        <golden folder> <work folder> [--update]

The scene is never in the repository: `python tools/fetch_test_assets.py` downloads it. Without it this test is SKIPPED (exit code 77),
with the command to run in the message. The work folder is a persistent copy of the sandbox project (in the build tree), so only the
first run pays for the cook (about 3.5 minutes, nearly all of it BC7 compression of 69 textures); later runs cook nothing.
The shots are unlit base colour with alpha-masked foliage, 320x180, compared with a tolerance (rasteriser rounding differs by GPU).
"""
import json
import shutil
import subprocess
import sys
import time
from pathlib import Path

PLAYER, COOKER, COMPARE = sys.argv[1], sys.argv[2], sys.argv[3]
SANDBOX, SPONZA, GOLDEN_DIR, WORK = Path(sys.argv[4]), Path(sys.argv[5]), Path(sys.argv[6]), Path(sys.argv[7])
UPDATE = "--update" in sys.argv
SKIP = 77
LOAD_LIMIT_SECONDS = 5.0  # player start + device + loading the cooked scene + 3 frames + exit; measured ~1 s on the dev machine
SIZE = (320, 180)
# (name, camera position, camera target): down the nave from the west end, and back from the east end
VIEWS = [("sponza_west_to_east", "-10 2 0", "10 3 0"), ("sponza_east_to_west", "9 2 0", "-10 4 0")]
failures = []


def check(name, condition, detail=""):
    print(f"{'PASS' if condition else 'FAIL'}: {name}" + (f"  ({detail})" if detail and not condition else ""))
    if not condition:
        failures.append(name)


if "--skip" in sys.argv:
    print("SKIPPED: " + sys.argv[sys.argv.index("--skip") + 1])
    sys.exit(SKIP)
fetch = Path(__file__).resolve().parents[2] / "tools" / "fetch_test_assets.py"
if not (SPONZA / "Sponza.gltf").exists() or subprocess.run([sys.executable, "-I", str(fetch), "--check"], capture_output=True).returncode != 0:
    print("SKIPPED: the Sponza test scene is not downloaded (or damaged). Run: python tools/fetch_test_assets.py")
    sys.exit(SKIP)

project = WORK / "project"
if not project.exists():
    WORK.mkdir(parents=True, exist_ok=True)
    shutil.copytree(SANDBOX, project, ignore=shutil.ignore_patterns(".cache"))
    shutil.copytree(SPONZA, project / "assets" / "sponza")
scan = subprocess.run([COOKER, "scan", "--project", str(project), "--fix"], capture_output=True, text=True, timeout=120)
check("scan --fix exits 0", scan.returncode == 0, scan.stderr)
assets = json.loads(scan.stdout)["assets"]
guid = next(a["guid"] for a in assets if a["path"].endswith("Sponza.gltf"))

started = time.monotonic()
cook = subprocess.run([COOKER, "cook", "--project", str(project)], capture_output=True, text=True, timeout=900)
cook_seconds = time.monotonic() - started
check("cook exits 0", cook.returncode == 0, cook.stdout[-500:] + cook.stderr[-500:])
report = json.loads(cook.stdout)["assets"]
cooked = sum(1 for a in report if a["status"] == "cooked")
print(f"cook: {cook_seconds:.1f} s, {cooked} of {len(report)} assets cooked this run (0 = already up to date)")
check("no asset failed to cook", all(a["status"] in ("cooked", "up-to-date", "upToDate", "skipped") for a in report),
      [a["path"] for a in report if a["status"] not in ("cooked", "up-to-date", "upToDate", "skipped")])
model = next((a for a in report if a["path"].endswith("Sponza.gltf")), None)
check("the model has 103 submeshes, 25 materials and 69 textures",
      model is not None and (model["status"] != "cooked" or (model["model"]["submeshes"] == 103 and model["subAssets"] == {"materials": 25, "textures": 69})),
      model)

for name, position, target in VIEWS:
    shot, stats_path = WORK / f"{name}.png", WORK / f"{name}.json"
    started = time.monotonic()
    player = subprocess.run(
        [PLAYER, "--headless", "--user-dir", str(WORK / "user"), "--project", str(project), "--frames", "3", "--screenshot", str(shot),
         "--stats", str(stats_path), "--set", "gpu.validation=true", "--set", f"render.width={SIZE[0]}", "--set", f"render.height={SIZE[1]}",
         "--set", f"render.debug_model={guid}", "--set", "render.model_materials=1", "--set", "render.debug_view=base_color",
         "--set", f"render.camera_position={position}", "--set", f"render.camera_target={target}"],
        capture_output=True, text=True, timeout=120)
    seconds = time.monotonic() - started
    check(f"{name}: player exits 0", player.returncode == 0, f"exit {player.returncode}: {player.stderr}")
    c = json.loads(stats_path.read_text()).get("counters", {}) if stats_path.exists() else {}
    print(f"{name}: player run {seconds:.2f} s (start, load the cooked scene, 3 frames, exit)")
    check(f"{name}: loaded in under {LOAD_LIMIT_SECONDS} s", seconds < LOAD_LIMIT_SECONDS, f"{seconds:.2f} s")
    check(f"{name}: zero validation errors and warnings, nothing leaked",
          c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0 and c.get("gpu.leaks") == 0, c)
    check(f"{name}: 25 materials and all 69 textures (five slots each, Task 5.1) ready, none failed or missing",
          c.get("asset.materials.loaded") == 25 and c.get("asset.materials.missing") == 0 and c.get("asset.materials.failed") == 0
          and c.get("asset.textures.ready") == 69 and c.get("asset.textures.failed") == 0 and c.get("asset.models.ready") == 1,
          {k: v for k, v in c.items() if k.startswith("asset.")})
    check(f"{name}: 103 draws per frame, 262267 triangles per frame",
          c.get("render.drawCalls") == 3 * 103 and c.get("render.triangles") == 3 * 262267,
          (c.get("render.drawCalls"), c.get("render.triangles")))
    golden = GOLDEN_DIR / f"{name}_{SIZE[0]}x{SIZE[1]}.png"
    if UPDATE:
        shutil.copyfile(shot, golden)
        print(f"updated {golden}")
        continue
    result = subprocess.run([COMPARE, str(shot), str(golden), "--tolerance", "10", "--max-diff-fraction", "0.01", "--diff", str(WORK / f"{name}_diff.png")],
                            capture_output=True, text=True, timeout=60)
    check(f"{name}: matches the golden image", result.returncode == 0, result.stdout + result.stderr)

print(f"{len(failures)} failure(s)")
sys.exit(1 if failures else 0)
