#!/usr/bin/env python3
"""End-to-end test of the player's command line (Task 0.5): exit codes and the stats file.

Usage: player_smoke.py <path to stok_player.exe>
"""
import json
import subprocess
import sys
import tempfile
from pathlib import Path

PLAYER = sys.argv[1]
EXIT_OK, EXIT_USAGE, EXIT_INPUT_FILE, EXIT_NOT_AVAILABLE = 0, 2, 3, 4  # player/src/exit_codes.hpp

failures = []


def run(*args):
    return subprocess.run([PLAYER, *args], capture_output=True, text=True, timeout=60)


def check(name, condition, detail=""):
    print(f"{'PASS' if condition else 'FAIL'}: {name}" + (f"  ({detail})" if detail and not condition else ""))
    if not condition:
        failures.append(name)


with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    stats_path = tmp / "s.json"

    # headless run: exactly 10 frames, valid stats
    r = run("--headless", "--frames", "10", "--stats", str(stats_path))
    check("headless run exits 0", r.returncode == EXIT_OK, f"exit {r.returncode}: {r.stderr}")
    stats = json.loads(stats_path.read_text()) if stats_path.exists() else {}
    check("stats file is valid JSON", bool(stats))
    check("stats: schemaVersion 1", stats.get("schemaVersion") == 1)
    check("stats: frames == 10", stats.get("frames") == 10, stats.get("frames"))
    check("stats: frameTimeMs has min/avg/max/p95",
          set(stats.get("frameTimeMs", {})) == {"min", "avg", "max", "p95"})
    check("stats: run.headless true, exitCode 0, framesRequested 10",
          stats.get("run", {}).get("headless") is True and stats["run"].get("exitCode") == 0
          and stats["run"].get("framesRequested") == 10, stats.get("run"))

    check("stats: run.tracy is a boolean (profiler compiled in or not)",
          isinstance(stats.get("run", {}).get("tracy"), bool), stats.get("run"))

    # seed
    r = run("--frames", "1", "--seed", "42", "--stats", str(stats_path))
    check("--seed 42 is recorded", r.returncode == EXIT_OK and
          json.loads(stats_path.read_text())["run"]["seed"] == 42)

    # input script
    script = tmp / "input.json"
    script.write_text(json.dumps({"events": [{"t": 0}, {"t": 1}, {"t": 2}]}))
    r = run("--frames", "1", "--input-script", str(script), "--stats", str(stats_path))
    check("--input-script with 3 events exits 0", r.returncode == EXIT_OK, r.stderr)
    check("stats: counters.inputEvents == 3",
          json.loads(stats_path.read_text())["counters"].get("inputEvents") == 3)

    r = run("--frames", "1", "--input-script", str(tmp / "missing.json"))
    check("missing input script exits 3", r.returncode == EXIT_INPUT_FILE, f"exit {r.returncode}")
    bad = tmp / "bad.json"
    bad.write_text("{ not json")
    r = run("--frames", "1", "--input-script", str(bad), "--stats", str(stats_path))
    check("invalid input script exits 3", r.returncode == EXIT_INPUT_FILE, f"exit {r.returncode}")
    check("failing run still writes stats with its exit code",
          json.loads(stats_path.read_text())["run"]["exitCode"] == EXIT_INPUT_FILE)
    bad.write_text('{"nothing": []}')
    r = run("--frames", "1", "--input-script", str(bad))
    check("input script without events array exits 3", r.returncode == EXIT_INPUT_FILE)

    # screenshot is not available yet
    r = run("--frames", "1", "--screenshot", str(tmp / "x.png"))
    check("--screenshot exits 4 (not available yet)", r.returncode == EXIT_NOT_AVAILABLE, f"exit {r.returncode}")
    check("--screenshot names Task 2.4 and writes no file", "2.4" in r.stderr and not (tmp / "x.png").exists())

    # usage errors
    for args in (["--bogus"], ["--frames", "abc"], ["--frames", "-3"], ["--frames"], ["--seed", "x"]):
        r = run(*args)
        check(f"usage error exits 2: {' '.join(args)}", r.returncode == EXIT_USAGE, f"exit {r.returncode}")

    # unwritable stats path
    blocker = tmp / "file.txt"
    blocker.write_text("x")
    r = run("--frames", "1", "--stats", str(blocker / "s.json"))
    check("unwritable --stats path exits 1", r.returncode == 1, f"exit {r.returncode}")

    # projects (Task 0.6): the real sandbox and fps_game projects of this repository
    repo = Path(__file__).resolve().parent.parent
    for folder, name in (("sandbox", "Sandbox"), ("fps_game", "Fps Game")):
        r = run("--frames", "1", "--project", str(repo / "projects" / folder), "--stats", str(stats_path))
        check(f"--project projects/{folder} exits 0 and logs '{name}'",
              r.returncode == EXIT_OK and f"project: {name} " in r.stdout, f"exit {r.returncode}: {r.stdout}{r.stderr}")
        check(f"stats: run.project == '{name}'", json.loads(stats_path.read_text())["run"].get("project") == name)
    r = run("--frames", "1", "--project", str(repo / "projects" / "sandbox" / "sandbox.stokproj"))
    check("--project accepts the .stokproj file itself", r.returncode == EXIT_OK, r.stderr)

    broken = tmp / "broken"
    broken.mkdir()
    (broken / "broken.stokproj").write_text('{"name": "Broken", "engineVersion": "9.9.9", "startScene": "s.scene"}')
    r = run("--frames", "1", "--project", str(broken), "--stats", str(stats_path))
    check("incompatible project exits 3 with a clear message", r.returncode == EXIT_INPUT_FILE and
          "was made for engine 9.9.9" in r.stderr, f"exit {r.returncode}: {r.stderr}")
    check("failed project still writes stats with exit code 3",
          json.loads(stats_path.read_text())["run"]["exitCode"] == EXIT_INPUT_FILE)
    r = run("--frames", "1", "--project", str(tmp / "no_such_folder"))
    check("missing project exits 3", r.returncode == EXIT_INPUT_FILE, f"exit {r.returncode}")

    # logging (Task 1.1): --log file, --log-level, and the counts in the stats
    log_path = tmp / "logs" / "player.log"
    r = run("--frames", "1", "--project", str(tmp / "no_such_folder"), "--log", str(log_path), "--stats", str(stats_path))
    check("--log writes the error to the file with its category",
          log_path.exists() and "[error] [player] cannot open project" in log_path.read_text(),
          log_path.read_text() if log_path.exists() else "no log file")
    check("errors go to stderr", "[error] [player]" in r.stderr, r.stderr)
    counters = json.loads(stats_path.read_text())["counters"]
    check("stats: log.errors == 1, log.warnings == 0", counters.get("log.errors") == 1 and counters.get("log.warnings") == 0,
          counters)
    r = run("--frames", "1", "--log-level", "off", "--project", str(tmp / "no_such_folder"))
    check("--log-level off silences the log but keeps the exit code",
          r.returncode == EXIT_INPUT_FILE and "[error]" not in r.stderr, r.stderr)
    r = run("--frames", "1", "--log-level", "loud")
    check("bad --log-level exits 2", r.returncode == EXIT_USAGE and "--log-level" in r.stderr, r.stderr)
    r = run("--frames", "1", "--log", str(blocker / "x.log"))
    check("unwritable --log exits 1", r.returncode == 1, f"exit {r.returncode}: {r.stderr}")

    # help
    r = run("--help")
    check("--help exits 0 and lists the flags", r.returncode == EXIT_OK and all(
        flag in r.stdout for flag in ("--headless", "--frames", "--stats", "--screenshot", "--input-script", "--seed", "--project", "--log", "--log-level")))

print(f"{'FAILED: ' + str(len(failures)) if failures else 'ALL PASSED'}")
sys.exit(1 if failures else 0)
