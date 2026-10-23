#!/usr/bin/env python3
"""The Phase 9 CC0 art cooks and loads (Task 9.0, decision 066): the KayKit dungeon kit, the KayKit skeleton enemy and the Kenney FPS kit,
downloaded by tools/fetch_test_assets.py, are scanned and cooked in a copy of the sandbox project, and three of the models (a wall, the
rigged enemy, the blaster) load in the headless player with zero validation messages. Screenshots are written to the work folder.

Usage: cc0_assets.py <stok_player.exe> <stok_cooker.exe> <sandbox project> <test_assets/external> <work folder>
Without the downloaded files this test is SKIPPED (exit code 77). The work folder persists, so later runs cook nothing.
"""
import json
import shutil
import subprocess
import sys
from pathlib import Path

PLAYER, COOKER = sys.argv[1], sys.argv[2]
SANDBOX, EXTERNAL, WORK = Path(sys.argv[3]), Path(sys.argv[4]), Path(sys.argv[5])
PACKS = ["cc0_dungeon", "cc0_skeletons", "cc0_fps_kit"]
# (model file name, camera position, camera target)
MODELS = [("wall.gltf.glb", "0 2 7", "0 2 0"), ("Skeleton_Minion.glb", "0 1.2 3.5", "0 0.9 0"), ("blaster.glb", "1.2 1.0 1.6", "0 0.4 0")]
failures = []


def check(name, condition, detail=""):
    print(f"{'PASS' if condition else 'FAIL'}: {name}" + (f"  ({detail})" if detail and not condition else ""))
    if not condition:
        failures.append(name)


fetch = Path(__file__).resolve().parents[1] / "tools" / "fetch_test_assets.py"
if any(not (EXTERNAL / p).is_dir() for p in PACKS) or subprocess.run([sys.executable, "-I", str(fetch), "--check"], capture_output=True).returncode != 0:
    print("SKIPPED: the CC0 packs are not downloaded (or damaged). Run: python tools/fetch_test_assets.py")
    sys.exit(77)

project = WORK / "project"
if not project.exists():
    WORK.mkdir(parents=True, exist_ok=True)
    shutil.copytree(SANDBOX, project, ignore=shutil.ignore_patterns(".cache", "models"))
    for pack in PACKS:
        shutil.copytree(EXTERNAL / pack, project / "assets" / pack)

scan = subprocess.run([COOKER, "scan", "--project", str(project), "--fix"], capture_output=True, text=True, timeout=120)
check("scan --fix exits 0", scan.returncode == 0, scan.stderr[-500:])
assets = json.loads(scan.stdout)["assets"] if scan.returncode == 0 else []
cook = subprocess.run([COOKER, "cook", "--project", str(project)], capture_output=True, text=True, timeout=900)
check("cook exits 0", cook.returncode == 0, cook.stdout[-800:] + cook.stderr[-500:])
report = json.loads(cook.stdout)["assets"] if cook.stdout.strip().startswith("{") else []
ours = [a for a in report if "/cc0_" in a["path"]]
bad = [(a["path"], a["status"], a["message"]) for a in ours if a["status"] not in ("cooked", "up-to-date", "upToDate", "skipped")]
models = [a for a in ours if a["type"] == "model"]
print(f"cook: {len(ours)} CC0 assets ({len(models)} models), {sum(a['status'] == 'cooked' for a in ours)} cooked this run")
check("every CC0 asset cooks", not bad and len(models) >= 30, bad or len(models))

for file_name, position, target in MODELS:
    guid = next((a["guid"] for a in assets if a["path"].endswith("/" + file_name)), None)
    check(f"{file_name}: found by the scan", guid is not None)
    if guid is None:
        continue
    tag = Path(file_name).stem.split(".")[0]
    shot, stats_path = WORK / f"{tag}.png", WORK / f"{tag}.json"
    run = subprocess.run(
        [PLAYER, "--headless", "--user-dir", str(WORK / "user"), "--project", str(project), "--frames", "3", "--screenshot", str(shot),
         "--stats", str(stats_path), "--set", "gpu.validation=true", "--set", "render.width=320", "--set", "render.height=180",
         "--set", f"render.debug_model={guid}", "--set", "render.model_materials=1",
         "--set", f"render.camera_position={position}", "--set", f"render.camera_target={target}"],
        capture_output=True, text=True, timeout=120)
    c = json.loads(stats_path.read_text()).get("counters", {}) if stats_path.exists() else {}
    check(f"{file_name}: player exits 0", run.returncode == 0, f"exit {run.returncode}: {run.stderr[-500:]}")
    check(f"{file_name}: loaded with its materials and textures, nothing failed",
          c.get("asset.models.ready") == 1 and c.get("asset.materials.failed") == 0 and c.get("asset.textures.failed") == 0
          and c.get("render.drawCalls", 0) > 0, {k: v for k, v in c.items() if k.startswith(("asset.", "render.draw"))})
    check(f"{file_name}: zero validation errors and warnings", c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0,
          (c.get("gpu.validation.errors"), c.get("gpu.validation.warnings")))
    print(f"     screenshot: {shot}")

print(f"{len(failures)} failure(s)")
sys.exit(1 if failures else 0)
