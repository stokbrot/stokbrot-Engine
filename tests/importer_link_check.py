#!/usr/bin/env python3
"""Fails if the engine library or the player link an importer library (decision 023).

Usage: importer_link_check.py stok_engine=<libs> stok_player=<libs> stok_importers=<libs>
CMake passes, per target, the generator-expression values of LINK_LIBRARIES and INTERFACE_LINK_LIBRARIES joined by ';'
(see tests/CMakeLists.txt). `stok_cooker` is expected to link them: the check also fails if it does NOT, because then
the check itself would be looking at the wrong thing.
"""
import re
import sys

# one substring per importer library; a target name or a path to the .lib both contain it
IMPORTER_LIBRARIES = ("fastgltf", "meshoptimizer", "xatlas", "simdjson", "directxtex", "stok_importers")


def libraries(text):
    return [item for item in re.split(r"[;\s]+", text) if item]


def main():
    forbidden_in = {}
    # a ';' inside an argument may or may not have split it on the way here, so rejoin and cut at the labels
    parts = re.split(r"(stok_engine|stok_player|stok_importers)=", " ".join(sys.argv[1:]))
    for label, value in zip(parts[1::2], parts[2::2]):
        found = sorted({lib for lib in libraries(value) for name in IMPORTER_LIBRARIES if name in lib.lower()})
        forbidden_in[label] = (found, libraries(value))
    failures = []
    for label in ("stok_engine", "stok_player", "stok_importers"):
        if label not in forbidden_in:
            failures.append(f"no link list was passed for {label}")
    if failures:
        print("\n".join(failures))
        return 1
    for label in ("stok_engine", "stok_player"):
        found, _ = forbidden_in[label]
        if found:
            failures.append(f"{label} links importer libraries: {', '.join(found)}")
    # the control: the importer side really does link them, so this check can see them
    control_found, control_all = forbidden_in["stok_importers"]
    for needed in ("fastgltf", "meshoptimizer", "xatlas", "directxtex"):
        if not any(needed in lib.lower() for lib in control_found):
            failures.append(f"control failed: stok_importers should link {needed}, saw: {control_all}")
    if failures:
        print("\n".join(failures))
        return 1
    for label in ("stok_engine", "stok_player"):
        print(f"ok: {label} links no importer library ({len(forbidden_in[label][1])} link entries checked)")
    print(f"ok: control: stok_importers links {', '.join(control_found)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
