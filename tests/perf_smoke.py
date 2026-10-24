#!/usr/bin/env python3
"""Smoke test of the perf harness (Task 10.0): `--benchmark stress_draws` runs a short headless pass on the GPU, writes the bench file and
the perf.* counters in --stats, and tools/perf_compare.py reads the file. The keys are checked, never the timings (CI machines differ).

Usage: perf_smoke.py <stok_player.exe> <tools/perf_compare.py>
"""
import json
import subprocess
import sys
import tempfile
from pathlib import Path

PLAYER, COMPARE = sys.argv[1], sys.argv[2]
failures = []


def check(name, ok, detail=""):
    print(("PASS " if ok else "FAIL ") + name + ("" if ok else "\n     " + str(detail)))
    if not ok:
        failures.append(name)


with tempfile.TemporaryDirectory(prefix="stok_perf_") as tmp:
    tmp = Path(tmp)
    bench, stats = tmp / "bench.json", tmp / "stats.json"
    r = subprocess.run([PLAYER, "--headless", "--benchmark", "stress_draws", "--bench-out", str(bench), "--stats", str(stats), "--user-dir", str(tmp / "user"),
                        "--frames", "40", "--set", "render.width=320", "--set", "render.height=180", "--set", "gpu.validation=true"],
                       capture_output=True, text=True, timeout=300)
    check("the benchmark run exits 0", r.returncode == 0, (r.stdout + r.stderr)[-800:])
    doc = json.loads(bench.read_text()) if bench.exists() else {}
    check("the bench file has the schema, the device and the resolution",
          doc.get("schemaVersion") == 1 and doc.get("benchmark") == "stress_draws" and doc.get("width") == 320 and doc.get("height") == 180 and bool(doc.get("device")), doc)
    check("it measured the frames after the warmup", doc.get("frames") == 20 and doc.get("warmup") == 20, (doc.get("frames"), doc.get("warmup")))
    check("cpu and gpu percentiles exist", all(k in doc.get("cpuMs", {}) and k in doc.get("gpuMs", {}) for k in ("p50", "p95", "p99", "max", "avg")), doc)
    check("the scene pass is timed", "scene" in doc.get("passesMs", {}), list(doc.get("passesMs", {})))
    check("the draw and triangle counts exist (GPU-culled draws are counted by render.gpuCull.*)", "draws" in doc and "triangles" in doc, (doc.get("draws"), doc.get("triangles")))

    c = json.loads(stats.read_text()).get("counters", {}) if stats.exists() else {}
    need = ["perf.frames", "perf.draws", "perf.triangles", "perf.cpu.p50Us", "perf.cpu.p95Us", "perf.cpu.p99Us", "perf.cpu.maxUs", "perf.gpu.p50Us", "perf.pass.scene.p50Us"]
    check("--stats carries the perf.* counters", all(k in c for k in need), [k for k in need if k not in c])
    check("zero errors and zero validation errors", c.get("log.errors") == 0 and c.get("gpu.validation.errors") == 0, {k: v for k, v in c.items() if "error" in k})

    same = subprocess.run([sys.executable, "-I", COMPARE, str(bench), str(bench), "--max-regress", "5"], capture_output=True, text=True)
    check("perf_compare of a file with itself passes", same.returncode == 0 and "gpuMs.p50" in same.stdout, same.stdout + same.stderr)
    slower = json.loads(bench.read_text())
    slower["gpuMs"]["p50"] = slower["gpuMs"]["p50"] * 2 + 1.0
    (tmp / "slower.json").write_text(json.dumps(slower))
    reg = subprocess.run([sys.executable, "-I", COMPARE, str(bench), str(tmp / "slower.json"), "--max-regress", "10"], capture_output=True, text=True)
    check("perf_compare flags a doubled gpu time", reg.returncode == 1 and "REGRESSION gpuMs.p50" in reg.stderr, reg.stdout + reg.stderr)

    bad = subprocess.run([PLAYER, "--headless", "--benchmark", "no_such_benchmark", "--user-dir", str(tmp / "user2")], capture_output=True, text=True, timeout=60)
    check("an unknown benchmark is a usage error (exit 2)", bad.returncode == 2 and "no_such_benchmark" in bad.stderr, bad.stderr)

print(f"{len(failures)} failure(s)")
sys.exit(1 if failures else 0)
