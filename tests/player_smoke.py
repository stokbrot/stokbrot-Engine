#!/usr/bin/env python3
"""End-to-end test of the player's command line (Task 0.5): exit codes and the stats file.

Usage: player_smoke.py <path to stok_player.exe>
"""
import json
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

PLAYER = sys.argv[1]
EXIT_OK, EXIT_USAGE, EXIT_INPUT_FILE, EXIT_NOT_AVAILABLE = 0, 2, 3, 4  # player/src/exit_codes.hpp

failures = []


_run_counter = 0
SCRATCH = None  # a fresh folder per run() call for user://, set below


def run(*args, env=None, own_user_dir=True, windowed=False):
    """Runs the player. Unless the test passes its own --user-dir, the run gets a private empty one,
    so a developer's real %APPDATA%\\Stokbrot settings can never leak into the tests. Runs are
    headless (SDL's dummy video driver) unless windowed=True: tests must not pop up windows."""
    global _run_counter
    extra = []
    if own_user_dir and "--user-dir" not in args:
        _run_counter += 1
        extra = ["--user-dir", str(SCRATCH / f"user{_run_counter}")]
    if not windowed and "--headless" not in args:
        extra.append("--headless")
    return subprocess.run([PLAYER, *extra, *args], capture_output=True, text=True, timeout=60, env=env)


def check(name, condition, detail=""):
    print(f"{'PASS' if condition else 'FAIL'}: {name}" + (f"  ({detail})" if detail and not condition else ""))
    if not condition:
        failures.append(name)


with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    SCRATCH = tmp / "scratch"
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
    user_dir = tmp / "the_user_dir"  # the folder behind user://
    user_dir.mkdir()
    user_cfg = user_dir / "user.cfg"  # user://user.cfg
    r, level = cvar_level("--project", str(layered))
    check("project.cfg sets a cvar", r.returncode == EXIT_OK and level == "warn", f"{r.stderr} / {level}")
    user_cfg.write_text('log.level = "error"\n')
    r, level = cvar_level("--project", str(layered), "--user-dir", str(user_dir))
    check("user://user.cfg beats project.cfg", level == "error", level)
    r, level = cvar_level("--project", str(layered), "--user-dir", str(user_dir), "--set", "log.level=debug")
    check("--set beats the user config", level == "debug", level)

    # bad --set values are usage errors, and say why
    for args, expected in ((["--set", "no.such=1"], "unknown cvar 'no.such'"),
                           (["--set", "log.level=loud"], "expects trace, debug, info"),
                           (["--set", "log.level"], "name=value"),
                           (["--set", "=5"], "name=value")):
        r = run("--frames", "1", *args)
        check(f"usage error exits 2: {' '.join(args)}", r.returncode == EXIT_USAGE and expected in r.stderr,
              f"exit {r.returncode}: {r.stderr}")

    # a malformed config file is a warning with file:line, never fatal
    user_cfg.write_text("log.level = warn\nthis is not a setting\nno.such = 1\n")
    r = run("--frames", "1", "--user-dir", str(user_dir), "--stats", str(stats_path))
    check("a malformed user config does not stop the run", r.returncode == EXIT_OK, f"exit {r.returncode}")
    check("the malformed lines are warned about with file:line",
          "user://user.cfg:2: expected 'name = value'" in r.stderr and "user://user.cfg:3: unknown cvar 'no.such'" in r.stderr,
          r.stderr)
    check("stats: log.warnings counts them", json.loads(stats_path.read_text())["counters"]["log.warnings"] == 2)
    check("the valid line of a partly bad config still applies",
          json.loads(stats_path.read_text())["run"].get("cvar.log.level") == "warn")

    # --save-config writes what changed to user://user.cfg, and the next run loads it
    saved_dir = tmp / "saved_user_dir"
    r = run("--frames", "1", "--set", "log.level=debug", "--user-dir", str(saved_dir), "--save-config")
    check("--save-config exits 0 and creates user://user.cfg (and its folder)",
          r.returncode == EXIT_OK and (saved_dir / "user.cfg").is_file(), r.stderr)
    check("the saved file lists the changed saved cvar", 'log.level = "debug"' in (saved_dir / "user.cfg").read_text(),
          (saved_dir / "user.cfg").read_text())
    r, level = cvar_level("--user-dir", str(saved_dir))
    check("the next run loads the saved value", level == "debug", level)
    empty_dir = tmp / "empty_user_dir"
    r = run("--frames", "1", "--user-dir", str(empty_dir), "--save-config")
    check("saving with nothing changed writes a file without settings",
          r.returncode == EXIT_OK and "log.level" not in (empty_dir / "user.cfg").read_text())
    r = run("--frames", "1", "--user-dir", str(blocker / "sub"), "--save-config")
    check("an unwritable user folder exits 1 and says so",
          r.returncode == 1 and "cannot create folder" in r.stderr and
          "cannot save the user config: nothing is mounted for user://" in r.stderr, f"exit {r.returncode}: {r.stderr}")

    # virtual file system (Task 1.3)
    vdir = tmp / "vfs_user_dir"
    r = run("--frames", "1", "--user-dir", str(vdir), "--stats", "user://out/stats.json", "--log", "user://logs/p.log")
    check("--stats user://... writes into the user folder (creating folders)",
          r.returncode == EXIT_OK and (vdir / "out" / "stats.json").is_file(), f"exit {r.returncode}: {r.stderr}")
    check("--log user://... writes the log into the user folder",
          (vdir / "logs" / "p.log").is_file() and "[info] [player]" in (vdir / "logs" / "p.log").read_text())
    vstats = json.loads((vdir / "out" / "stats.json").read_text())
    check("stats: vfs counters are recorded (engine.cfg was read, nothing failed)",
          vstats["counters"].get("vfs.reads", 0) >= 1 and vstats["counters"].get("vfs.failures") == 0, vstats["counters"])
    check("stats: a missing optional user.cfg is a miss, not a failure", vstats["counters"].get("vfs.misses", 0) >= 1)

    for bad_stats, expected in (("engine://stats.json", "no writable mount"),
                                ("project://stats.json", "no writable mount"),
                                ("user://../escape.json", "'..' is not allowed"),
                                ("nosuch://stats.json", "unknown scheme")):
        r = run("--frames", "1", "--project", str(layered), "--stats", bad_stats)
        check(f"--stats {bad_stats} exits 1 with a clear reason",
              r.returncode == 1 and expected in r.stderr, f"exit {r.returncode}: {r.stderr}")
    check("a refused --stats path wrote nothing outside the user folder", not (tmp / "escape.json").exists())

    (vdir / "in.json").write_text(json.dumps({"events": [{}, {}, {}]}))
    r = run("--frames", "1", "--user-dir", str(vdir), "--input-script", "user://in.json", "--stats", str(stats_path))
    check("--input-script user://... reads through the VFS",
          r.returncode == EXIT_OK and json.loads(stats_path.read_text())["counters"].get("inputEvents") == 3,
          f"exit {r.returncode}: {r.stderr}")
    r = run("--frames", "1", "--user-dir", str(vdir), "--input-script", "user://missing.json")
    check("a missing virtual --input-script exits 3", r.returncode == EXIT_INPUT_FILE, f"exit {r.returncode}: {r.stderr}")

    check("a project gets its .cache/ folder (cache://) created", (layered / ".cache").is_dir())

    # memory tools (Task 1.4): the per-frame arena and the per-tag statistics
    r = run("--frames", "5", "--stats", str(stats_path))
    counters = json.loads(stats_path.read_text())["counters"]
    check("stats: the frame arena defaults to 1024 KiB", counters.get("frameArena.capacityBytes") == 1024 * 1024, counters)
    check("stats: the arena block is reported under the temp memory tag",
          counters.get("memory.temp.currentBytes") == 1024 * 1024 and counters.get("memory.temp.allocations") == 1, counters)
    check("stats: tags nobody used are left out", "memory.render.currentBytes" not in counters)
    arena_dir = tmp / "arena_user_dir"
    arena_dir.mkdir()
    (arena_dir / "user.cfg").write_text("mem.frame_arena_kib = 64\n")
    r = run("--frames", "1", "--user-dir", str(arena_dir), "--stats", str(stats_path))
    check("a config layer can set the read-only frame arena size",
          json.loads(stats_path.read_text())["counters"].get("frameArena.capacityBytes") == 64 * 1024, r.stderr)
    r = run("--frames", "1", "--set", "mem.frame_arena_kib=64")
    check("the read-only arena size cannot be changed with --set", r.returncode == EXIT_USAGE and "read-only" in r.stderr,
          f"exit {r.returncode}: {r.stderr}")
    (arena_dir / "user.cfg").write_text("mem.frame_arena_kib = 0\n")
    r = run("--frames", "1", "--user-dir", str(arena_dir), "--stats", str(stats_path))
    check("an invalid arena size is warned about and the default stays",
          r.returncode == EXIT_OK and "must be between 1 and 1048576 KiB" in r.stderr and
          json.loads(stats_path.read_text())["counters"].get("frameArena.capacityBytes") == 1024 * 1024, r.stderr)

    # job system (Task 1.6)
    r = run("--frames", "1", "--stats", str(stats_path))
    counters = json.loads(stats_path.read_text())["counters"]
    check("stats: the job system runs with at least one thread and counts its work",
          counters.get("jobs.threads", 0) >= 1 and counters.get("jobs.parallelForCalls") == 0, counters)
    r = run("--frames", "1", "--stats", str(stats_path), "--set", "jobs.single_threaded=true")
    stats = json.loads(stats_path.read_text())
    check("--set jobs.single_threaded=true works and is listed in the stats",
          r.returncode == EXIT_OK and stats["run"].get("cvar.jobs.single_threaded") is True, r.stderr)
    user_jobs = tmp / "jobs_user_dir"
    user_jobs.mkdir()
    (user_jobs / "user.cfg").write_text("jobs.threads = 3\n")
    r = run("--frames", "1", "--user-dir", str(user_jobs), "--stats", str(stats_path))
    check("jobs.threads from a config layer sets the thread count",
          json.loads(stats_path.read_text())["counters"].get("jobs.threads") == 3, r.stderr)
    r = run("--frames", "1", "--set", "jobs.threads=2")
    check("jobs.threads is read-only at runtime", r.returncode == EXIT_USAGE and "read-only" in r.stderr, r.stderr)
    (user_jobs / "user.cfg").write_text("jobs.threads = 5000\n")
    r = run("--frames", "1", "--user-dir", str(user_jobs), "--stats", str(stats_path))
    check("an impossible jobs.threads is warned about and ignored",
          r.returncode == EXIT_OK and "must be between 0 and 256" in r.stderr, r.stderr)

    # window, fixed-step clock and main loop (Task 1.7)
    def sim(*args):
        """Runs the player and returns (result, counters, run) from its stats."""
        result = run("--stats", str(stats_path), *args)
        stats_json = json.loads(stats_path.read_text()) if stats_path.exists() else {}
        return result, stats_json.get("counters", {}), stats_json.get("run", {})

    def expected_ticks(frames, dt_ns, rate, max_frame_ns=250_000_000):
        return frames * min(dt_ns, max_frame_ns) * rate // 1_000_000_000  # exact integer arithmetic

    r, c, info = sim("--frames", "600", "--fixed-dt", "0.016666667")
    check("600 frames at a fixed 1/60 s give exactly 600 ticks at 60 Hz",
          r.returncode == EXIT_OK and c.get("sim.frames") == 600 and c.get("sim.ticks") == 600 and c.get("sim.tickRate") == 60,
          f"{c} {r.stderr}")
    check("a headless run uses SDL's dummy video driver", info.get("videoDriver") == "dummy", info)
    check("stats: the fixed frame time is recorded in nanoseconds", info.get("fixedDtNanoseconds") == 16_666_667, info)
    check("a fixed-dt run does not skip or clamp frames", c.get("sim.skippedFrames") == 0 and c.get("sim.clampedFrames") == 0, c)

    for frames, dt, rate in ((100, 0.02, 60), (250, 0.004, 60), (97, 0.0333, 60), (1000, 0.001, 60)):
        dt_ns = round(dt * 1e9)
        r, c, info = sim("--frames", str(frames), "--fixed-dt", str(dt))
        check(f"{frames} frames of {dt} s give exactly {expected_ticks(frames, dt_ns, rate)} ticks",
              c.get("sim.ticks") == expected_ticks(frames, dt_ns, rate), f"{c.get('sim.ticks')} {r.stderr}")

    r, c, info = sim("--frames", "10", "--fixed-dt", "0.5")
    check("long frames are clamped to 250 ms: 15 ticks each, all 10 frames counted as clamped",
          c.get("sim.ticks") == 150 and c.get("sim.clampedFrames") == 10, c)

    tick_project = tmp / "tick30"
    tick_project.mkdir()
    (tick_project / "tick30.stokproj").write_text(
        '{"name": "Tick30", "engineVersion": "0.1.0", "startScene": "s.scene", "settings": {"fixedTickRate": 30}}')
    r, c, info = sim("--frames", "100", "--fixed-dt", "0.02", "--project", str(tick_project))
    check("the project setting fixedTickRate sets the tick rate (30 Hz: 2 s = 60 ticks)",
          c.get("sim.tickRate") == 30 and c.get("sim.ticks") == 60 and info.get("cvar.sim.tick_rate") == 30, f"{c} {info}")
    (tick_project / "config").mkdir()
    (tick_project / "config" / "project.cfg").write_text("sim.tick_rate = 50\n")
    r, c, info = sim("--frames", "100", "--fixed-dt", "0.02", "--project", str(tick_project))
    check("project.cfg overrides the project file's fixedTickRate", c.get("sim.tickRate") == 50 and c.get("sim.ticks") == 100, c)

    tick_user = tmp / "tick_user"
    tick_user.mkdir()
    (tick_user / "user.cfg").write_text("sim.tick_rate = 120\nsim.max_frame_time_ms = 100\n")
    r, c, info = sim("--frames", "100", "--fixed-dt", "0.01", "--user-dir", str(tick_user))
    check("the user config sets tick rate and maximum frame time (120 Hz, 1 s = 120 ticks)",
          c.get("sim.tickRate") == 120 and c.get("sim.ticks") == 120, c)
    r, c, info = sim("--frames", "4", "--fixed-dt", "1", "--user-dir", str(tick_user))
    check("a configured maximum frame time clamps (100 ms at 120 Hz = 12 ticks a frame)",
          c.get("sim.ticks") == 48 and c.get("sim.clampedFrames") == 4, c)

    r = run("--frames", "1", "--set", "sim.tick_rate=30")
    check("the tick rate cannot be changed at runtime", r.returncode == EXIT_USAGE and "read-only" in r.stderr, r.stderr)
    for bad_dt in ("0", "-1", "abc", "11", "0.01x", ""):
        r = run("--frames", "1", "--fixed-dt", bad_dt)
        check(f"--fixed-dt '{bad_dt}' is a usage error", r.returncode == EXIT_USAGE and "--fixed-dt" in r.stderr,
              f"exit {r.returncode}: {r.stderr}")
    (tick_user / "user.cfg").write_text("sim.tick_rate = 5000\napp.frame_sleep_ms = 500\n")
    r, c, info = sim("--frames", "10", "--fixed-dt", "0.1", "--user-dir", str(tick_user))
    check("an impossible tick rate or sleep time is warned about and the defaults stay",
          r.returncode == EXIT_OK and c.get("sim.tickRate") == 60 and "must be between 1 and 1000" in r.stderr and
          "must be between 0 and 100" in r.stderr, f"{c} {r.stderr}")

    # real time (no --fixed-dt): ticks follow the wall clock at the configured rate
    started = time.monotonic()
    r, c, info = sim("--frames", "60", "--set", "app.frame_sleep_ms=20")
    wall = time.monotonic() - started
    # 60 frames contain only 59 measured 20 ms sleeps (the last sleep happens after the last frame was
    # timed), and a sleep is never shorter than requested: 59 x 20 ms x 60 Hz = 70.8, so at least 70 ticks
    check("a real-time run advances the simulation with the clock (at least 70 ticks, never more than the wall time allows)",
          r.returncode == EXIT_OK and c.get("sim.frames") == 60 and 70 <= c.get("sim.ticks", 0) <= wall * 60 + 1,
          f"ticks={c.get('sim.ticks')} wall={wall:.2f}s {r.stderr}")
    check("a real-time headless run never counts frames as skipped", c.get("sim.skippedFrames") == 0, c)

    # default user folder: %APPDATA%\Stokbrot\<project name or "player">, with an unsafe name made safe
    appdata = tmp / "appdata"
    env = {**os.environ, "APPDATA": str(appdata)}
    r = run("--frames", "1", "--set", "log.level=debug", "--save-config", env=env, own_user_dir=False)
    check("without --user-dir the user folder is %APPDATA%/Stokbrot/player",
          r.returncode == EXIT_OK and (appdata / "Stokbrot" / "player" / "user.cfg").is_file(), f"{r.stderr}")
    odd = tmp / "odd"
    odd.mkdir()
    (odd / "odd.stokproj").write_text('{"name": "Bad:Name/x?.", "engineVersion": "0.1.0", "startScene": "s.scene"}')
    r = run("--frames", "1", "--project", str(odd), "--set", "log.level=debug", "--save-config", env=env, own_user_dir=False)
    check("a project's user folder is named after it, unsafe characters replaced",
          r.returncode == EXIT_OK and (appdata / "Stokbrot" / "Bad_Name_x_" / "user.cfg").is_file(),
          f"{sorted(p.name for p in (appdata / 'Stokbrot').glob('*'))} {r.stderr}")

    # help
    r = run("--help")
    check("--help exits 0 and lists the flags", r.returncode == EXIT_OK and all(
        flag in r.stdout for flag in ("--headless", "--frames", "--stats", "--screenshot", "--input-script", "--seed", "--project", "--log", "--log-level",
        "--set", "--user-dir", "--save-config", "--fixed-dt")))

print(f"{'FAILED: ' + str(len(failures)) if failures else 'ALL PASSED'}")
sys.exit(1 if failures else 0)
