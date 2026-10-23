"""Download the large third-party test scenes into the git-ignored test_assets/external/ (Task 3.8, decision 023).

    python tools/fetch_test_assets.py            download what is missing or damaged, verify everything
    python tools/fetch_test_assets.py --check    only verify; exit 0 when all files are there and match, 1 otherwise
    python tools/fetch_test_assets.py --update-manifest
                                                 maintainers only: download the files of the pinned commit and rewrite the SHA-256
                                                 values in tools/test_assets_manifest.json (after changing "commit" or "files")

What is fetched is listed in tools/test_assets_manifest.json: the repository, one pinned commit (never a branch name, so the bytes never
change) and, for every file, its SHA-256. A file whose hash differs is deleted and reported: a changed or truncated download is never used.
The HDRI is Poly Haven "Venice Sunset" 1k (CC0).
Phase 9 game art (Task 9.0, decision 066), each pinned to a commit of its own repository: cc0_dungeon (KayKit Dungeon Remastered, CC0),
cc0_skeletons (KayKit Character Pack Skeletons: the rigged enemy, CC0), cc0_fps_kit (Kenney Starter Kit FPS: blaster, sounds, sprites, CC0;
font Lilita One, SIL OFL 1.1). Licences are downloaded with the files and listed in THIRD_PARTY_NOTICES.md.
Sponza is the Khronos glTF-Sample-Assets copy of the Crytek Sponza scene by Frank Meinl (CC BY 3.0, see THIRD_PARTY_NOTICES.md).
"""
import hashlib
import json
import sys
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
MANIFEST = Path(__file__).with_name("test_assets_manifest.json")
EXTERNAL = ROOT / "test_assets" / "external"


def sha256(path):
    digest = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def download(url, target):
    target.parent.mkdir(parents=True, exist_ok=True)
    part = target.with_name(target.name + ".part")
    with urllib.request.urlopen(url, timeout=120) as response, open(part, "wb") as f:
        while True:
            block = response.read(1 << 20)
            if not block:
                break
            f.write(block)
    part.replace(target)


def main():
    manifest = json.loads(MANIFEST.read_text())
    update = "--update-manifest" in sys.argv
    check_only = "--check" in sys.argv
    problems = 0
    for scene in manifest["scenes"]:
        folder = EXTERNAL / scene["folder"]
        # a scene may name its own repository and commit (Task 9.0: CC0 packs); otherwise the manifest's
        repository, commit = scene.get("repository", manifest["repository"]), scene.get("commit", manifest["commit"])
        base = "/".join(p for p in (f"https://raw.githubusercontent.com/{repository}/{commit}", scene["path"]) if p)
        for name, expected in sorted(scene["files"].items()):
            target = folder / name
            if update:
                if not target.exists() or not expected:
                    download(f"{base}/{name}", target)
                scene["files"][name] = sha256(target)
                continue
            if target.exists() and sha256(target) == expected:
                continue
            if target.exists():
                print(f"{target}: hash differs, removing")
                target.unlink()
            if check_only:
                print(f"missing or damaged: {target}")
                problems += 1
                continue
            print(f"downloading {scene['folder']}/{name}")
            try:
                download(f"{base}/{name}", target)
            except OSError as error:
                print(f"  failed: {error}")
                problems += 1
                continue
            if sha256(target) != expected:
                print(f"  SHA-256 mismatch for {name}: the download is not the pinned file, removing it")
                target.unlink()
                problems += 1
    for item in manifest.get("downloads", []):  # single files from elsewhere (Task 5.7: a CC0 HDRI), pinned by SHA-256
        target = EXTERNAL / item["folder"] / item["name"]
        if update:
            if not target.exists():
                download(item["url"], target)
            item["sha256"] = sha256(target)
            continue
        if target.exists() and sha256(target) == item["sha256"]:
            continue
        if target.exists():
            print(f"{target}: hash differs, removing")
            target.unlink()
        if check_only:
            print(f"missing or damaged: {target}")
            problems += 1
            continue
        print(f"downloading {item['folder']}/{item['name']}")
        try:
            download(item["url"], target)
        except OSError as error:
            print(f"  failed: {error}")
            problems += 1
            continue
        if sha256(target) != item["sha256"]:
            print(f"  SHA-256 mismatch for {item['name']}: the download is not the pinned file, removing it")
            target.unlink()
            problems += 1
    if update:
        MANIFEST.write_text(json.dumps(manifest, indent=2, sort_keys=False) + "\n")
        print(f"manifest updated: {sum(len(s['files']) for s in manifest['scenes'])} files")
        return 0
    if problems:
        print(f"{problems} problem(s)")
        return 1
    print("test assets OK: " + ", ".join([f"{s['folder']} ({len(s['files'])} files)" for s in manifest["scenes"]] + [d["folder"] + "/" + d["name"] for d in manifest.get("downloads", [])]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
