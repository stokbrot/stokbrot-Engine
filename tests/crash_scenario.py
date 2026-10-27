#!/usr/bin/env python3
"""Crash reports (Task 12.3): every --crash-test kind leaves a minidump and a log tail in <user dir>/crashes and a non-zero exit code;
the dump symbolizes to the crash-test function (when cdb.exe exists); STOK_TEST_FAIL_GPU=1 exits with code 4 and a readable message.

Usage: crash_scenario.py <stok_player.exe> <repo root>
"""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

PLAYER, ROOT = Path(sys.argv[1]), Path(sys.argv[2])
failures = []
ENV = dict(os.environ, STOK_NO_MESSAGEBOX="1")


def check(name, ok, detail=""):
    print(("PASS " if ok else "FAIL ") + name + ("" if ok else "\n     " + str(detail)))
    if not ok:
        failures.append(name)


sys.path.insert(0, str(ROOT / "tools"))
import symbolize_dump  # noqa: E402

with tempfile.TemporaryDirectory(prefix="stok_crash_") as tmp:
    for kind, function, text in (("access", "crashTestAccessViolation", "0xC0000005"), ("abort", "crashTestAbort", "abort() called"),
                                 ("exception", "crashTestUncaughtException", "uncaught exception")):
        user = Path(tmp) / kind
        r = subprocess.run([str(PLAYER), "--headless", "--frames", "2", "--user-dir", str(user), "--crash-test", kind], capture_output=True,
                           text=True, env=ENV, timeout=120)
        dumps = list((user / "crashes").glob("*.dmp"))
        logs = list((user / "crashes").glob("*.log"))
        check(f"{kind}: the process fails", r.returncode != 0, r.returncode)
        check(f"{kind}: a dump and a log tail are written", len(dumps) == 1 and len(logs) == 1 and dumps[0].stat().st_size > 10000, (dumps, logs))
        if logs:
            tail = logs[0].read_text(errors="replace")
            check(f"{kind}: the log tail names the reason and the lines before", text in tail and "crashing on purpose" in tail, tail[:400])
        if dumps and symbolize_dump.find_cdb():
            out = subprocess.run([sys.executable, "-I", str(ROOT / "tools" / "symbolize_dump.py"), str(dumps[0]), str(PLAYER.parent)],
                                 capture_output=True, text=True, timeout=300).stdout
            check(f"{kind}: the symbolized stack names {function}", function in out, out[-600:])
        elif dumps:
            print(f"SKIP {kind}: cdb.exe not found, stack not checked")
    r = subprocess.run([str(PLAYER), "--headless-vulkan", "--frames", "1", "--user-dir", str(Path(tmp) / "gpu")], capture_output=True, text=True,
                       env=dict(ENV, STOK_TEST_FAIL_GPU="1"), timeout=60)
    check("a missing GPU exits with 4 and says what to do", r.returncode == 4 and "graphics" in r.stderr and "driver" in r.stderr,
          f"{r.returncode}: {r.stderr}")
    r = subprocess.run([str(PLAYER), "--headless", "--frames", "1", "--crash-test", "bogus"], capture_output=True, text=True, timeout=60)
    check("an unknown crash kind is a usage error", r.returncode == 2, r.returncode)

print("crash_scenario:", "FAILED" if failures else "all checks passed")
sys.exit(1 if failures else 0)
