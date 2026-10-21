#!/usr/bin/env python3
"""End-to-end test of `stok_cooker cook`: models are imported into cache://cooked, cooking is incremental and deterministic.

Usage: cooker_cook.py <stok_cooker.exe> <sandbox project folder> <test_assets/models folder>
Works on a temporary copy of a project; never touches the repository or the real user folder.
"""
import json
import shutil
import struct
import zlib
import subprocess
import sys
import tempfile
from pathlib import Path


def run(cooker, *args):
    result = subprocess.run([cooker, *args], capture_output=True, text=True, timeout=120)
    return result


def cook(cooker, project, *extra):
    result = run(cooker, "cook", "--project", str(project), *extra)
    try:
        report = json.loads(result.stdout)
    except json.JSONDecodeError as error:
        raise AssertionError(f"stdout is not a JSON report ({error}):\n{result.stdout!r}\nstderr:\n{result.stderr}")
    return result.returncode, report


def check(condition, message):
    if not condition:
        raise AssertionError(message)
    print(f"ok: {message}")


def statuses(report):
    return {Path(a["path"]).name: a["status"] for a in report["assets"]}


def read_header(path):
    data = path.read_bytes()
    magic, version, asset_type, type_version, importer_version = struct.unpack_from("<4sHHHH", data, 0)
    high, low, payload_size, source_hash = struct.unpack_from("<QQQQ", data, 16)
    return {"magic": magic, "version": version, "type": asset_type, "typeVersion": type_version,
            "importerVersion": importer_version, "guid": f"{high:016x}{low:016x}", "payloadSize": payload_size,
            "sourceHash": source_hash, "size": len(data)}


def make_png(width, height):
    """A deterministic RGB gradient PNG (stdlib only)."""
    rows = b"".join(b"\x00" + bytes(v for x in range(width) for v in (x * 255 // (width - 1), y * 255 // (height - 1), 128))
                    for y in range(height))

    def chunk(kind, data):
        body = kind + data
        return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body))

    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def main():
    cooker, sandbox, models = sys.argv[1], Path(sys.argv[2]), Path(sys.argv[3])
    with tempfile.TemporaryDirectory(prefix="stok_cooker_cook_") as tmp:
        project = Path(tmp) / "project"
        shutil.copytree(sandbox, project, ignore=shutil.ignore_patterns(".cache", "assets", "scenes"))  # only the test models below
        assets = project / "assets" / "models"
        shutil.copytree(models, assets)
        (project / "assets" / "notes.png").write_bytes(make_png(64, 64))

        # scan --fix gives every asset its meta; cook itself never writes into the project
        scan = run(cooker, "scan", "--project", str(project), "--fix")
        check(scan.returncode == 0, "scan --fix creates the metas")
        check(not (project / ".cache").exists(), "scanning does not create the cache folder")

        code, report = cook(cooker, project)
        check(code == 0 and report["ok"], "cook exits 0")
        check(report["cooked"] == 5 and report["skipped"] == 0 and report["failed"] == 0,
              "four models and the png are cooked")
        by_name = {Path(a["path"]).name: a for a in report["assets"]}
        notes = by_name["notes.png"]
        check(notes["status"] == "cooked" and notes["texture"]["format"] == "bc7_srgb" and notes["texture"]["mipLevels"] == 7,
              "the png is cooked to BC7 sRGB with 7 mip levels")
        check(notes["texture"]["width"] == 64 and notes["texture"]["psnrDb"] > 35 and notes["texture"]["maxError"] < 40,
              "the texture report carries size and decode-back error")
        notes_header = read_header(project / ".cache" / "cooked" / f"{notes['guid']}.stok")
        check(notes_header["type"] == 2 and notes_header["size"] == notes["cookedBytes"], "the cooked texture has type 2 (texture)")

        cooked_dir = project / ".cache" / "cooked"
        files = sorted(cooked_dir.glob("*.stok"))
        subs = sum(a.get("subAssets", {}).get("materials", 0) + a.get("subAssets", {}).get("textures", 0) for a in report["assets"])
        check(subs == 6 and len(files) == 5 + subs, "five assets and their six sub-assets (five glTF materials and the cutout image) are in .cache/cooked")
        first = {}
        for name in ("box.gltf", "multi_node.gltf", "grid.glb", "notes.png"):
            entry = by_name[name]
            path = cooked_dir / f"{entry['guid']}.stok"
            header = read_header(path)
            check(header["magic"] == b"STOK" and header["version"] == 1 and header["type"] == (2 if name.endswith(".png") else 1),
                  f"{name}: cooked header has magic STOK, format 1 and the right asset type")
            check(header["guid"] == entry["guid"] and header["size"] == 64 + header["payloadSize"] == entry["cookedBytes"],
                  f"{name}: guid and sizes in the header match the report")
            first[name] = path.read_bytes()
        grid = by_name["grid.glb"]["model"]
        check(grid["trianglesPerLod"][0] == 2048 and grid["trianglesPerLod"][0] > grid["trianglesPerLod"][1] > grid["trianglesPerLod"][2],
              "the grid reports a strictly decreasing triangle count per LOD level")
        check(by_name["box.gltf"]["model"]["submeshes"] == 1 and by_name["multi_node.gltf"]["model"]["instances"] == 3,
              "the report carries the model statistics")

        code, report = cook(cooker, project)
        check(code == 0 and report["cooked"] == 0 and report["upToDate"] == 5, "a second cook finds everything up to date")

        # a hand-written .mat is an asset of its own (cooked type 3); an unknown key fails it with the key named
        mat = project / "assets" / "wall.mat"
        mat.write_text('{"alphaMode": "mask", "alphaCutoff": 0.25, "doubleSided": true}')
        check(run(cooker, "scan", "--project", str(project), "--fix").returncode == 0, "scan --fix gives the .mat a meta")
        code, report = cook(cooker, project)
        wall = {Path(a["path"]).name: a for a in report["assets"]}["wall.mat"]
        check(code == 0 and wall["status"] == "cooked" and report["cooked"] == 1, "the .mat is cooked, the rest stays up to date")
        wall_header = read_header(cooked_dir / f"{wall['guid']}.stok")
        check(wall_header["type"] == 3 and wall_header["payloadSize"] == 192, "the cooked material has type 3 and a 192 byte payload")
        mat.write_text('{"colour": 1}')
        code, report = cook(cooker, project)
        wall = {Path(a["path"]).name: a for a in report["assets"]}["wall.mat"]
        check(code != 0 and wall["status"] == "failed" and "colour" in wall["message"], "a .mat with an unknown key fails and names it")
        mat.unlink()
        (project / "assets" / "wall.mat.meta").unlink()

        # --force cooks again and writes the same bytes (deterministic importer)
        code, report = cook(cooker, project, "--force")
        check(code == 0 and report["cooked"] == 5, "--force cooks everything again")
        for name, expected in first.items():
            entry = {Path(a["path"]).name: a for a in report["assets"]}[name]
            check((cooked_dir / f"{entry['guid']}.stok").read_bytes() == expected, f"{name}: cooking twice gives a byte-identical file")

        # changing the settings in one model's .meta makes only that model stale
        meta = assets / "grid.glb.meta"
        meta_json = json.loads(meta.read_text())
        meta_json["settings"] = {"lodRatios": [0.5]}
        meta.write_text(json.dumps(meta_json))
        code, report = cook(cooker, project)
        check(code == 0 and statuses(report)["grid.glb"] == "cooked" and statuses(report)["box.gltf"] == "upToDate"
              and statuses(report)["multi_node.gltf"] == "upToDate",
              "changing the settings of one model recooks only that model")
        grid_levels = {Path(a["path"]).name: a for a in report["assets"]}["grid.glb"]["model"]["trianglesPerLod"]
        check(len(grid_levels) == 2, "the new lodRatios setting produced two levels")

        # --only
        guid = {Path(a["path"]).name: a["guid"] for a in report["assets"]}["box.gltf"]
        code, report = cook(cooker, project, "--only", guid, "--force")
        check(code == 0 and len(report["assets"]) == 1 and report["cooked"] == 1, "--only cooks just that asset")
        code, report = cook(cooker, project, "--only", "0123456789abcdef0123456789abcdef")
        check(code == 1 and not report["ok"] and report["failed"] == 1, "--only with an unknown guid fails (exit 1)")

        # a broken source fails with a message, the other models still cook
        (assets / "broken.gltf").write_text("this is not a glTF")
        run(cooker, "scan", "--project", str(project), "--fix")
        code, report = cook(cooker, project)
        broken = {Path(a["path"]).name: a for a in report["assets"]}["broken.gltf"]
        check(code == 1 and not report["ok"] and broken["status"] == "failed" and broken["message"],
              "a broken glTF fails with a message (exit 1)")
        check(statuses(report)["box.gltf"] == "upToDate", "the other models are unaffected by the failure")
        guid_broken = broken["guid"]
        check(not (cooked_dir / f"{guid_broken}.stok").exists(), "a failed cook leaves no file behind")

        # usage errors
        check(run(cooker, "cook").returncode == 2, "cook without --project is a usage error (exit 2)")
        check(run(cooker, "cook", "--project", str(project), "--only", "nope").returncode == 2, "an invalid --only guid is a usage error")
        check(run(cooker, "cook", "--project", str(project / "missing")).returncode == 2, "a missing project is exit 2")
        check(run(cooker, "cook", "--project", str(project), "--bogus").returncode == 2, "an unknown argument is exit 2")
    print("cooker_cook: all checks passed")


if __name__ == "__main__":
    main()
