#!/usr/bin/env python3
"""Runs the real assertion failure (Task 1.1): it must log file(line) and terminate the process.

Usage: assert_smoke.py <stok_assert_demo.exe> <asserts: on|off>
  asserts=on  : debug and development builds, STOK_ASSERT is active
  asserts=off : release builds, STOK_ASSERT is compiled out (STOK_VERIFY is always active)
"""
import subprocess
import sys
import tempfile
from pathlib import Path

DEMO, ASSERTS = sys.argv[1], sys.argv[2] == "on"
failures = []


def check(name, condition, detail=""):
    print(f"{'PASS' if condition else 'FAIL'}: {name}" + (f"  ({detail})" if detail and not condition else ""))
    if not condition:
        failures.append(name)


def run(mode, log):
    return subprocess.run([DEMO, mode, str(log)], capture_output=True, text=True, timeout=60)


with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)

    # VERIFY is always on: the process must die and say where
    log = tmp / "verify.log"
    r = run("verify", log)
    check("failed VERIFY terminates the process", r.returncode != 0 and "assertion compiled out" not in r.stdout,
          f"exit {r.returncode}")
    for where, text in (("stderr", r.stderr), ("log file", log.read_text() if log.exists() else "")):
        check(f"failed VERIFY is in the {where} with file(line)",
              "VERIFY failed: " in text and "assert_demo.cpp(" in text, text)
        check(f"failed VERIFY is in the {where} with condition and message",
              "(1 + 1 == 3) math is broken: 42" in text, text)
        check(f"failed VERIFY is critical in the {where}", "[critical] [assert]" in text, text)

    # ASSERT depends on the build
    log = tmp / "assert.log"
    r = run("assert", log)
    if ASSERTS:
        check("failed ASSERT terminates the process", r.returncode != 0 and "compiled out" not in r.stdout,
              f"exit {r.returncode}")
        check("failed ASSERT is logged with file(line)",
              "ASSERT failed: " in r.stderr and "assert_demo.cpp(" in r.stderr, r.stderr)
    else:
        check("ASSERT is compiled out in release builds", r.returncode == 0 and "assertion compiled out" in r.stdout,
              f"exit {r.returncode}: {r.stdout}{r.stderr}")

    # wrong usage
    r = subprocess.run([DEMO], capture_output=True, text=True, timeout=60)
    check("no arguments is a usage error", r.returncode == 2)

print(f"{'FAILED: ' + str(len(failures)) if failures else 'ALL PASSED'}")
sys.exit(1 if failures else 0)
