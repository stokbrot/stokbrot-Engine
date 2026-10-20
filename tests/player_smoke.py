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

    # cvars and config layers (Task 1.2)
    check("engine_assets/config/engine.cfg is copied next to the player",
          (Path(PLAYER).parent / "engine_assets" / "config" / "engine.cfg").is_file())

    def cvar_level(*args):
        """Runs the player and returns (result, effective log.level as recorded in the stats)."""
        result = run("--frames", "1", "--stats", str(stats_path), *args)
        recorded = json.loads(stats_path.read_text()).get("run", {}).get("cvar.log.level") if stats_path.exists() else None
        return result, recorded

    r, level = cvar_level()
    check("a cvar at its default is not listed in the stats", r.returncode == EXIT_OK and level is None, level)
    r, level = cvar_level("--set", "log.level=debug")
    check("--set changes a cvar and the stats list it", r.returncode == EXIT_OK and level == "debug", f"{r.stderr} / {level}")
    r, level = cvar_level("--log-level", "error")
    check("--log-level is the same as --set log.level=...", r.returncode == EXIT_OK and level == "error", level)

    # layers: project.cfg < user config < --set
    layered = tmp / "layered"
    (layered / "config").mkdir(parents=True)
    (layered / "layered.stokproj").write_text('{"name": "Layered", "engineVersion": "0.1.0", "startScene": "s.scene"}')
    (layered / "config" / "project.cfg").write_text("# project defaults\nlog.level = warn\n")
    user_cfg = tmp / "user.cfg"
    r, level = cvar_level("--project", str(layered))
    check("project.cfg sets a cvar", r.returncode == EXIT_OK and level == "warn", f"{r.stderr} / {level}")
    user_cfg.write_text('log.level = "error"\n')
    r, level = cvar_level("--project", str(layered), "--user-config", str(user_cfg))
    check("the user config beats project.cfg", level == "error", level)
    r, level = cvar_level("--project", str(layered), "--user-config", str(user_cfg), "--set", "log.level=debug")
    check("--set beats the user config", level == "debug", level)

    # bad --set values are usage errors, and say why
    for args, expected in ((["--set", "no.such=1"], "unknown cvar 'no.such'"),
                           (["--set", "log.level=loud"], "expects trace, debug, info"),
                           (["--set", "log.level"], "name=value"),
                           (["--set", "=5"], "name=value"),
                           (["--save-config"], "--user-config")):
        r = run("--frames", "1", *args)
        check(f"usage error exits 2: {' '.join(args)}", r.returncode == EXIT_USAGE and expected in r.stderr,
              f"exit {r.returncode}: {r.stderr}")

    # a malformed config file is a warning with file:line, never fatal
    user_cfg.write_text("log.level = warn\nthis is not a setting\nno.such = 1\n")
    r = run("--frames", "1", "--user-config", str(user_cfg), "--stats", str(stats_path))
    check("a malformed user config does not stop the run", r.returncode == EXIT_OK, f"exit {r.returncode}")
    check("the malformed lines are warned about with file:line",
          "user.cfg:2: expected 'name = value'" in r.stderr and "user.cfg:3: unknown cvar 'no.such'" in r.stderr, r.stderr)
    check("stats: log.warnings counts them", json.loads(stats_path.read_text())["counters"]["log.warnings"] == 2)
    check("the valid line of a partly bad config still applies",
          json.loads(stats_path.read_text())["run"].get("cvar.log.level") == "warn")

    # --save-config writes what changed, and the next run loads it
    saved = tmp / "saved" / "user.cfg"
    r = run("--frames", "1", "--set", "log.level=debug", "--user-config", str(saved), "--save-config")
    check("--save-config exits 0 and creates the file (and its folder)", r.returncode == EXIT_OK and saved.is_file(), r.stderr)
    check("the saved file lists the changed saved cvar", 'log.level = "debug"' in saved.read_text(), saved.read_text())
    r, level = cvar_level("--user-config", str(saved))
    check("the next run loads the saved value", level == "debug", level)
    r = run("--frames", "1", "--user-config", str(tmp / "saved" / "empty.cfg"), "--save-config")
    check("saving with nothing changed writes a file without settings",
          "log.level" not in (tmp / "saved" / "empty.cfg").read_text())
    r = run("--frames", "1", "--user-config", str(blocker / "user.cfg"), "--save-config")
    check("an unwritable user config path exits 1", r.returncode == 1, f"exit {r.returncode}: {r.stderr}")

    # help
    r = run("--help")
    check("--help exits 0 and lists the flags", r.returncode == EXIT_OK and all(
        flag in r.stdout for flag in ("--headless", "--frames", "--stats", "--screenshot", "--input-script", "--seed", "--project", "--log", "--log-level",
        "--set", "--user-config", "--save-config")))

print(f"{'FAILED: ' + str(len(failures)) if failures else 'ALL PASSED'}")
sys.exit(1 if failures else 0)
