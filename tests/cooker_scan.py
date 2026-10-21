#!/usr/bin/env python3
"""End-to-end test of `stok_cooker scan`: JSON on stdout, exit codes, --fix, rename, duplicates.

Usage: cooker_scan.py <stok_cooker.exe> <sandbox project folder>
Works on a temporary copy of a project; never touches the repository or the real user folder.
"""
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


def scan(cooker, project, *extra):
    result = subprocess.run([cooker, "scan", "--project", str(project), *extra], capture_output=True, text=True, timeout=60)
    try:
        report = json.loads(result.stdout)
    except json.JSONDecodeError as error:
        raise AssertionError(f"stdout is not a JSON report ({error}):\n{result.stdout!r}\nstderr:\n{result.stderr}")
    return result.returncode, report


def check(condition, message):
    if not condition:
        raise AssertionError(message)
    print(f"ok: {message}")


def main():
    cooker, sandbox = sys.argv[1], Path(sys.argv[2])
    with tempfile.TemporaryDirectory(prefix="stok_cooker_scan_") as tmp:
        project = Path(tmp) / "project"
        shutil.copytree(sandbox, project)
        shutil.rmtree(project / "assets", ignore_errors=True)  # the sandbox's own crate: this test starts from a project without assets

        code, report = scan(cooker, project)
        check(code == 0 and report["ok"] and report["stats"]["assets"] == 0, "sandbox without an assets folder scans clean (exit 0)")

        assets = project / "assets"
        (assets / "props").mkdir(parents=True)
        (assets / "crate.png").write_bytes(b"not really a png")
        (assets / "props" / "barrel.gltf").write_text("{}")

        code, report = scan(cooker, project)
        check(code == 0 and len(report["missingMetas"]) == 2 and not (assets / "crate.png.meta").exists(),
              "without --fix missing metas are listed and nothing is written")

        code, report = scan(cooker, project, "--fix")
        check(code == 0 and len(report["createdMetas"]) == 2 and (assets / "crate.png.meta").is_file(), "--fix creates both metas")
        guids = {a["path"]: a["guid"] for a in report["assets"]}
        meta_text = (assets / "crate.png.meta").read_text()

        code, report = scan(cooker, project, "--fix")
        check(code == 0 and report["createdMetas"] == [] and (assets / "crate.png.meta").read_text() == meta_text,
              "a second --fix scan creates nothing and rewrites nothing")

        (assets / "moved").mkdir()
        shutil.move(assets / "crate.png", assets / "moved" / "box.png")
        shutil.move(assets / "crate.png.meta", assets / "moved" / "box.png.meta")
        code, report = scan(cooker, project)
        moved = {a["path"]: a["guid"] for a in report["assets"]}
        check(code == 0 and moved.get("project://assets/moved/box.png") == guids["project://assets/crate.png"],
              "moving a file with its meta keeps the guid")

        (assets / "props" / "barrel.gltf").unlink()
        code, report = scan(cooker, project)
        check(code == 0 and report["orphanMetas"] == ["project://assets/props/barrel.gltf.meta"], "a deleted source leaves a reported orphan meta (exit 0)")

        shutil.copy(assets / "moved" / "box.png", assets / "box_copy.png")
        shutil.copy(assets / "moved" / "box.png.meta", assets / "box_copy.png.meta")
        code, report = scan(cooker, project, "--fix")
        check(code == 1 and len(report["duplicates"]) == 1 and not report["ok"], "a copied file with its meta is a duplicate guid (exit 1)")
        check((assets / "box_copy.png.meta").read_text() == (assets / "moved" / "box.png.meta").read_text(), "--fix did not re-assign the duplicate")

        (assets / "box_copy.png.meta").write_text("{ broken")
        code, report = scan(cooker, project, "--fix")
        check(code == 1 and len(report["invalidMetas"]) == 1, "an invalid meta fails the scan (exit 1)")

    for arguments, expected in [([], 0), (["scan"], 2), (["scan", "--project"], 2), (["scan", "--project", "no_such_folder"], 2), (["frobnicate"], 2)]:
        result = subprocess.run([cooker, *arguments], capture_output=True, text=True, timeout=60)
        check(result.returncode == expected, f"stok_cooker {' '.join(arguments)!r} exits {expected}")
    print("PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
