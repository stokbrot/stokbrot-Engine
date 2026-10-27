#!/usr/bin/env python3
"""SDK scenario (Task 12.4): install the engine, make a project from the game_code template, build its module against the installed SDK, run it.

`cmake --install <build dir> --prefix <tmp>/sdk`, then `stok_editor --new-project` (template game_code) outside the repository, configure and build
`code/` with CMAKE_PREFIX_PATH=<tmp>/sdk (find_package(Stokbrot), stok_add_game_module), then run `<tmp>/sdk/bin/stok_player.exe --headless` on the project:
the module must load with the template's one component and one system, with zero errors. Needs a VS developer shell (cl, ninja) and the release preset.

Usage: sdk_scenario.py <build dir> <repository root>
"""
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

BUILD, REPO = Path(sys.argv[1]), Path(sys.argv[2])
failures = []


def check(name, ok, detail=""):
    print(("PASS " if ok else "FAIL ") + name + ("" if ok else "\n     " + str(detail)))
    if not ok:
        failures.append(name)


def run(args, **kw):
    return subprocess.run([str(a) for a in args], capture_output=True, text=True, timeout=1500, **kw)


if shutil.which("cl") is None or shutil.which("ninja") is None:
    print("SKIP: cl or ninja not on PATH (run from a VS developer shell)")
    sys.exit(77)

with tempfile.TemporaryDirectory(prefix="stok_sdk_") as tmp:
    tmp = Path(tmp)
    sdk, games = tmp / "sdk", tmp / "games"
    games.mkdir()
    r = run(["cmake", "--install", BUILD, "--prefix", sdk])
    check("cmake --install succeeds", r.returncode == 0, r.stdout[-600:] + r.stderr[-600:])
    bin_dir = sdk / "bin"
    check("the SDK holds the tools, the engine, engine_assets, templates, headers, the import library and the package",
          all(p.exists() for p in (bin_dir / "stok_player.exe", bin_dir / "stok_editor.exe", bin_dir / "stok_cooker.exe", bin_dir / "stok_engine.dll", bin_dir / "engine_assets",
                                   bin_dir / "templates" / "game_code", sdk / "include" / "stok" / "game" / "game_module.hpp", sdk / "include" / "glm" / "glm.hpp",
                                   sdk / "include" / "entt" / "entt.hpp", sdk / "lib" / "stok_engine.lib", sdk / "lib" / "cmake" / "Stokbrot" / "StokbrotConfig.cmake")),
          sorted(p.name for p in sdk.rglob("*") if p.is_dir() and p.parent == sdk))
    check("no test DLLs and no game module in the SDK", not (bin_dir / "stok_probe_module.dll").exists() and not (bin_dir / "fps_game.dll").exists())

    r = run([bin_dir / "stok_editor.exe", "--new-project", "Sdk Game", "--dir", games, "--template", "game_code", "--user-dir", tmp / "user"])
    project = games / "Sdk Game"
    check("the editor makes a project from the game_code template", r.returncode == 0 and (project / "code" / "CMakeLists.txt").exists(), r.stdout[-400:] + r.stderr[-400:])
    module_cpp = (project / "code" / "src" / "module.cpp").read_text() if (project / "code" / "src" / "module.cpp").exists() else ""
    check("{{ident}} became Sdk_Game in the code and no placeholder is left", "Sdk_Game.Spin" in module_cpp and "{{" not in module_cpp, module_cpp[:300])

    build = tmp / "code_build"
    r = run(["cmake", "-S", project / "code", "-B", build, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", f"-DCMAKE_PREFIX_PATH={sdk}"])
    check("the project's code configures with find_package(Stokbrot)", r.returncode == 0, r.stdout[-800:] + r.stderr[-800:])
    r = run(["cmake", "--build", build])
    check("the module builds against the SDK", r.returncode == 0, r.stdout[-1500:] + r.stderr[-800:])
    check("the module landed next to the player", (bin_dir / "Sdk_Game.dll").exists(), sorted(p.name for p in bin_dir.glob("Sdk*")))

    stats_file = tmp / "stats.json"
    r = run([bin_dir / "stok_player.exe", "--headless", "--headless-vulkan", "--project", project / "Sdk Game.stokproj", "--user-dir", tmp / "user",
             "--frames", "10", "--fixed-dt", "0.016666667", "--stats", stats_file])
    check("the player runs the project and exits 0", r.returncode == 0, (r.stdout + r.stderr)[-800:])
    c = json.loads(stats_file.read_text()).get("counters", {}) if stats_file.exists() else {}
    check("the module loaded with one component and one system, zero errors",
          c.get("game.module.loaded") == 1 and c.get("game.module.components") == 1 and c.get("game.module.systems") == 1
          and c.get("log.errors") == 0 and c.get("gpu.validation.errors") == 0, {k: v for k, v in c.items() if k.startswith("game.module") or "error" in k})

print(f"{len(failures)} failure(s)")
sys.exit(1 if failures else 0)
