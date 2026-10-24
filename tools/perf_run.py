#!/usr/bin/env python3
"""Runs a benchmark several times headless and keeps the median run (by GPU p50) as the result file (Task 10.0).

Usage: perf_run.py NAME --out RESULT.json [--player build/release/bin/stok_player.exe] [--runs 3] [--project projects/fps_game] [--set NAME=VALUE ...]

The `level` benchmark needs a cooked project: run `stok_cooker cook --project projects/fps_game` first.
Prints each run's spread; a spread of the GPU p50 above 5% is reported as noisy (repeat the run).
"""
import argparse
import json
import subprocess
import sys
import tempfile
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("name")
    parser.add_argument("--out", required=True)
    parser.add_argument("--player", default="build/release/bin/stok_player.exe")
    parser.add_argument("--runs", type=int, default=3)
    parser.add_argument("--project")
    parser.add_argument("--set", action="append", default=[])
    args = parser.parse_args()

    player = Path(args.player).resolve()
    if not player.exists():
        print(f"no player at {player}", file=sys.stderr)
        return 1
    results = []
    with tempfile.TemporaryDirectory(prefix="stok_perf_run_") as tmp:
        tmp = Path(tmp)
        for i in range(args.runs):
            result = tmp / f"run{i}.json"
            command = [str(player), "--headless", "--benchmark", args.name, "--bench-out", str(result), "--user-dir", str(tmp / f"user{i}")]
            if args.project:
                command += ["--project", args.project]
            for assignment in args.set:
                command += ["--set", assignment]
            r = subprocess.run(command, capture_output=True, text=True)
            if r.returncode != 0 or not result.exists():
                print(f"run {i} failed (exit {r.returncode}):\n{r.stdout[-600:]}{r.stderr[-600:]}", file=sys.stderr)
                return 1
            results.append(json.loads(result.read_text()))
    results.sort(key=lambda d: d["gpuMs"]["p50"])
    median = results[len(results) // 2]
    low, high = results[0]["gpuMs"]["p50"], results[-1]["gpuMs"]["p50"]
    spread = (high - low) / median["gpuMs"]["p50"] * 100.0 if median["gpuMs"]["p50"] > 0 else 0.0
    print(f"{args.name}: gpu p50 {low:.3f} / {median['gpuMs']['p50']:.3f} / {high:.3f} ms over {args.runs} runs (spread {spread:.1f}%{' - NOISY, repeat' if spread > 5 else ''}); "
          f"cpu p50 {median['cpuMs']['p50']:.3f} ms; median run -> {args.out}")
    Path(args.out).parent.mkdir(parents=True, exist_ok=True)
    Path(args.out).write_text(json.dumps(median, indent=2, sort_keys=True) + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
