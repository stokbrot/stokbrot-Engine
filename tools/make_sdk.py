#!/usr/bin/env python3
"""One command for the engine SDK (Task H5): configure + build the `sdk` preset (release, no tests, no project modules), install, optionally zip.

    python tools/make_sdk.py [--out DIR] [--zip] [--fresh]

Incremental by default (build/sdk is kept), prints the time of each step. Runs from any shell: when `cl` is not on PATH the Visual Studio
environment is loaded from vcvars64.bat first (vswhere, then the usual install folders).
"""
import argparse
import os
import shutil
import subprocess
import sys
import time
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent


def findVcvars64():
    pf86 = os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")
    vswhere = Path(pf86) / "Microsoft Visual Studio" / "Installer" / "vswhere.exe"
    if vswhere.exists():
        r = subprocess.run([str(vswhere), "-latest", "-products", "*", "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                            "-property", "installationPath"], capture_output=True, text=True)
        line = r.stdout.strip().splitlines()[0] if r.stdout.strip() else ""
        candidate = Path(line) / "VC" / "Auxiliary" / "Build" / "vcvars64.bat"
        if line and candidate.exists():
            return candidate
    for year in ("2022", "2019"):
        for edition in ("Community", "Professional", "Enterprise", "BuildTools"):
            candidate = Path(r"C:\Program Files\Microsoft Visual Studio") / year / edition / "VC" / "Auxiliary" / "Build" / "vcvars64.bat"
            if candidate.exists():
                return candidate
    return None


def step(name, command, env_prefix):
    start = time.perf_counter()
    print(f"== {name}: {command}", flush=True)
    r = subprocess.run(f'{env_prefix}{command}', shell=True, cwd=REPO)
    seconds = time.perf_counter() - start
    timings.append((name, seconds))
    if r.returncode != 0:
        print(f"FAILED: {name} (exit {r.returncode}) after {seconds:.1f} s")
        sys.exit(r.returncode)


timings = []
parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
parser.add_argument("--out", type=Path, default=REPO / "build" / "sdk_install", help="install folder (default build/sdk_install)")
parser.add_argument("--zip", action="store_true", help="also write <out>.zip")
parser.add_argument("--fresh", action="store_true", help="configure again from scratch")
args = parser.parse_args()

prefix = ""
if shutil.which("cl") is None:
    vcvars = findVcvars64()
    if vcvars is None:
        print("cannot find Visual Studio (vcvars64.bat); run this from a VS developer shell")
        sys.exit(2)
    prefix = f'call "{vcvars}" >nul && '
out = args.out.resolve()
configure = "cmake --preset sdk" + (" --fresh" if args.fresh else "")
step("configure", configure, prefix)
step("build", "cmake --build --preset sdk", prefix)
step("install", f'cmake --install build/sdk --prefix "{out}"', prefix)
for f in (REPO / "tools" / "sdk_root").iterdir():  # launchers and START HERE.txt at the SDK root, so nobody has to dig into bin/
    shutil.copy2(f, out / f.name)
manual = REPO / "docs" / "manual" / "Stokbrot_Engine_Manual.pdf"
if manual.exists():
    shutil.copy2(manual, out / manual.name)
else:
    print("note: no manual PDF found (python tools/make_manual.py); the SDK ships without it")
if args.zip:
    start = time.perf_counter()
    archive = shutil.make_archive(str(out), "zip", root_dir=str(out))
    timings.append(("zip", time.perf_counter() - start))
    print("wrote", archive)
print("== SDK ready:", out)
for name, seconds in timings:
    print(f"   {name:<10}{seconds:7.1f} s")
print(f"   {'total':<10}{sum(s for _, s in timings):7.1f} s")
