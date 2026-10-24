#!/usr/bin/env python3
"""Compares two benchmark result files written by `stok_player --benchmark NAME` (Task 10.0).

Usage: perf_compare.py BEFORE.json AFTER.json [--max-regress PERCENT] [--metric cpuMs.p50 ...]

Prints a table of the frame times (CPU, GPU) and the GPU passes, median/p95/p99, with the ratio AFTER/BEFORE.
Exit code 1 when a checked metric (default: cpuMs.p50 and gpuMs.p50) is more than --max-regress percent slower (default: never fails),
2 for unreadable files or a different benchmark/resolution.
"""
import argparse
import json
import sys


def load(path):
    with open(path, encoding="utf-8") as f:
        doc = json.load(f)
    if doc.get("schemaVersion") != 1:
        sys.exit(f"{path}: not a benchmark result (schemaVersion 1)")
    return doc


def metric(doc, name):
    group, key = name.split(".")
    if group.startswith("pass:"):
        return doc["passesMs"].get(group[5:], {}).get(key)
    return doc[group][key]


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("before")
    parser.add_argument("after")
    parser.add_argument("--max-regress", type=float, default=None, help="fail when a checked metric is this many percent slower")
    parser.add_argument("--metric", action="append", help="metric to check, e.g. cpuMs.p50, gpuMs.p95, pass:scene.p50")
    args = parser.parse_args()

    before, after = load(args.before), load(args.after)
    if before["benchmark"] != after["benchmark"] or (before["width"], before["height"]) != (after["width"], after["height"]):
        print(f"different benchmark or resolution: {before['benchmark']} {before['width']}x{before['height']} vs "
              f"{after['benchmark']} {after['width']}x{after['height']}", file=sys.stderr)
        return 2

    rows = []
    for group in ("cpuMs", "gpuMs"):
        for key in ("p50", "p95", "p99"):
            rows.append((f"{group}.{key}", f"{group}.{key}"))
    for name in sorted(set(before["passesMs"]) | set(after["passesMs"])):
        for key in ("p50", "p95"):
            rows.append((f"pass:{name}.{key}", f"pass:{name}.{key}"))

    print(f"{before['benchmark']} {before['width']}x{before['height']}  device: {after['device']}")
    print(f"{'metric':32} {'before ms':>10} {'after ms':>10} {'after/before':>13}")
    for label, name in rows:
        b, a = metric(before, name), metric(after, name)
        if b is None or a is None:
            continue
        ratio = f"{a / b:.2f}x" if b > 0 else "-"
        print(f"{label:32} {b:10.3f} {a:10.3f} {ratio:>13}")
    print(f"{'draws (avg)':32} {before['draws']:10.0f} {after['draws']:10.0f}")
    print(f"{'triangles (avg)':32} {before['triangles']:10.0f} {after['triangles']:10.0f}")

    failed = False
    if args.max_regress is not None:
        for name in args.metric or ["cpuMs.p50", "gpuMs.p50"]:
            b, a = metric(before, name), metric(after, name)
            if b and a and a > b * (1.0 + args.max_regress / 100.0):
                print(f"REGRESSION {name}: {b:.3f} -> {a:.3f} ms (more than {args.max_regress}%)", file=sys.stderr)
                failed = True
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
