#!/usr/bin/env python3
"""Prints the stack of a Stokbrot crash dump (Task 12.3) with cdb from the Windows SDK "Debugging Tools".

Usage: symbolize_dump.py <file.dmp> <folder with the .pdb files (the build's bin folder)>
Exit codes: 0 stack printed, 2 usage, 3 cdb.exe not found.
"""
import glob
import os
import shutil
import subprocess
import sys


def find_cdb():
    found = shutil.which("cdb")
    if found:
        return found
    for root in (os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)"), os.environ.get("ProgramFiles", r"C:\Program Files")):
        for path in glob.glob(os.path.join(root, "Windows Kits", "*", "Debuggers", "x64", "cdb.exe")):
            return path
    return None


def main():
    if len(sys.argv) != 3:
        print(__doc__, file=sys.stderr)
        return 2
    dump, symbols = sys.argv[1], sys.argv[2]
    cdb = find_cdb()
    if not cdb:
        print("symbolize_dump: cdb.exe not found (install the Windows SDK 'Debugging Tools for Windows')", file=sys.stderr)
        return 3
    # .ecxr switches to the exception context; k prints its stack
    result = subprocess.run([cdb, "-z", dump, "-y", symbols, "-lines", "-c", ".ecxr;k 30;q"], capture_output=True, text=True, timeout=120)
    print(result.stdout)
    return 0


if __name__ == "__main__":
    sys.exit(main())
