#!/usr/bin/env python3
"""The fetched CC0 skeleton enemy in a known pose (Task 9.4): an entity with an Animator plays "Walking_A" in the headless player; after exactly
N fixed ticks the screenshot is compared with a golden. A second shot at another time must differ from the first (the pose really moves),
and the render list must have deformed (skinned) draws.

Usage: enemy_pose_golden.py <stok_player.exe> <stok_cooker.exe> <stok_golden_compare.exe> <sandbox project> <test_assets/external>
                            <golden folder> <work folder (the cc0_assets one)> [--update]
Without the downloaded packs this test is SKIPPED (exit code 77). It reuses the work folder of cc0_assets (the cook is up to date there).
"""
import json
import shutil
import subprocess
import sys
from pathlib import Path

PLAYER, COOKER, COMPARE = sys.argv[1], sys.argv[2], sys.argv[3]
SANDBOX, EXTERNAL, GOLDEN_DIR, WORK = Path(sys.argv[4]), Path(sys.argv[5]), Path(sys.argv[6]), Path(sys.argv[7])
UPDATE = "--update" in sys.argv
PACKS = ["cc0_dungeon", "cc0_skeletons", "cc0_fps_kit"]
SIZE = (320, 180)
TICK = 1.0 / 60.0
# (name, ticks): clip time = (ticks - 1) / 60 s, because the first frame builds the pose at t = 0
SHOTS = [("enemy_walk_a", 31), ("enemy_walk_b", 46)]
failures = []


def check(name, condition, detail=""):
    print(f"{'PASS' if condition else 'FAIL'}: {name}" + (f"  ({detail})" if detail and not condition else ""))
    if not condition:
        failures.append(name)


fetch = Path(__file__).resolve().parents[2] / "tools" / "fetch_test_assets.py"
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
guid = next(a["guid"] for a in json.loads(scan.stdout)["assets"] if a["path"].endswith("/Skeleton_Minion.glb"))
cook = subprocess.run([COOKER, "cook", "--project", str(project)], capture_output=True, text=True, timeout=900)
check("cook exits 0", cook.returncode == 0, cook.stdout[-500:] + cook.stderr[-500:])


def entity(n, name, position, **components):
    comps = {"Name": {"value": name}, "Transform": {"position": position, "rotation": [0, 0, 0, 1], "scale": [1, 1, 1]}}
    comps.update(components)
    return {"id": f"{n:032x}", "components": comps}


scene = {"format": "stok.scene", "version": 1, "entities": [
    entity(1, "enemy", [0, 0, 0], MeshRenderer={"model": guid}, Animator={"clip": "Walking_A"}),
    entity(2, "eye", [0, 1.1, 3.6], Camera={"fovY": 0.9}),
]}
(project / "scenes").mkdir(exist_ok=True)
(project / "scenes" / "enemy_pose.scene").write_text(json.dumps(scene))

shots = {}
for name, ticks in SHOTS:
    shot, stats_path = WORK / f"{name}.png", WORK / f"{name}.json"
    run = subprocess.run(
        [PLAYER, "--headless", "--headless-vulkan", "--user-dir", str(WORK / "user"), "--project", str(project), "--scene", str(project / "scenes" / "enemy_pose.scene"),
         "--frames", str(ticks), "--fixed-dt", repr(TICK), "--screenshot", str(shot), "--stats", str(stats_path),
         "--set", "gpu.validation=true", "--set", f"render.width={SIZE[0]}", "--set", f"render.height={SIZE[1]}"],
        capture_output=True, text=True, timeout=120)
    check(f"{name}: player exits 0", run.returncode == 0, f"exit {run.returncode}: {(run.stdout + run.stderr)[-600:]}")
    c = json.loads(stats_path.read_text()).get("counters", {}) if stats_path.exists() else {}
    check(f"{name}: one animator ran every tick, no failures", c.get("anim.runtime.animators") == 1 and c.get("anim.updates", 0) >= ticks - 1 and
          c.get("anim.runtime.failed") == 0, {k: v for k, v in c.items() if k.startswith("anim")})
    check(f"{name}: skinned draws were drawn (the skin pass ran)", c.get("render.skin.instances", 0) > 0,
          {k: v for k, v in c.items() if k.startswith("render.skin")})
    check(f"{name}: zero validation errors and warnings", c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0,
          (c.get("gpu.validation.errors"), c.get("gpu.validation.warnings")))
    shots[name] = shot
    golden = GOLDEN_DIR / f"{name}_{SIZE[0]}x{SIZE[1]}.png"
    if UPDATE:
        shutil.copyfile(shot, golden)
        print(f"updated {golden}")
        continue
    result = subprocess.run([COMPARE, str(shot), str(golden), "--tolerance", "10", "--max-diff-fraction", "0.005", "--diff", str(WORK / f"{name}_diff.png")],
                            capture_output=True, text=True, timeout=60)
    check(f"{name}: matches the golden image", result.returncode == 0, result.stdout + result.stderr)

if not UPDATE:
    differ = subprocess.run([COMPARE, str(shots["enemy_walk_a"]), str(shots["enemy_walk_b"]), "--tolerance", "10", "--max-diff-fraction", "0.0001"],
                            capture_output=True, text=True, timeout=60)
    check("the two times show different poses (the golden compare of A against B must FAIL)", differ.returncode != 0, differ.stdout)

print(f"{len(failures)} failure(s)")
sys.exit(1 if failures else 0)
