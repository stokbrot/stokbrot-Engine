#!/usr/bin/env python3
"""Task 13.10: checks that the engine manual names everything public.

Checked: every public header module (engine/include/stok/<module>), every function of the gameplay facade
(the STOK_API functions of stok/game/gameplay.hpp), every cvar and every reflected component of the player
(from `stok_player --dump-reference`). Lists what is missing and exits 1 if anything is.

  python tests/manual_coverage.py [--player PATH]
"""
import argparse
import html
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import make_manual  # noqa: E402


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--player")
    a = ap.parse_args()
    player = Path(a.player) if a.player else make_manual.find_player()
    if not player:
        print("no stok_player.exe found: build a preset or pass --player")
        return 2

    ref = make_manual.dump_reference(player, None)
    body, _ = make_manual.build_html(player, None)
    text = html.unescape(re.sub(r"<[^>]+>", " ", body))

    missing = {"module": [], "facade function": [], "cvar": [], "component": []}

    for d in sorted((ROOT / "engine" / "include" / "stok").iterdir()):
        if d.is_dir() and not re.search(r"stok/%s\b|\b%s\b" % (d.name, d.name), text):
            missing["module"].append(d.name)

    header = (ROOT / "engine" / "include" / "stok" / "game" / "gameplay.hpp").read_text(encoding="utf-8")
    funcs = sorted({m.group(1) for m in re.finditer(r"^STOK_API [^\n(]*?\b(\w+)\(", header, re.M)})
    for f in funcs:
        pat = r"\b%s\s*\(" % re.escape(f) if f.islower() else r"\b%s\b" % re.escape(f)  # plain words like "find" need a call
        if not re.search(pat, text):
            missing["facade function"].append(f)

    for c in ref["cvars"]:
        if c["name"] not in text:
            missing["cvar"].append(c["name"])
    for c in ref["components"]:
        if not re.search(r"\b%s\b" % re.escape(c["name"]), text):
            missing["component"].append(c["name"])

    bad = 0
    for kind, names in missing.items():
        for n in names:
            print("MISSING %s: %s" % (kind, n))
            bad += 1
    print("checked %d modules, %d facade functions, %d cvars, %d components: %d missing"
          % (len([d for d in (ROOT / 'engine' / 'include' / 'stok').iterdir() if d.is_dir()]), len(funcs), len(ref["cvars"]), len(ref["components"]), bad))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
