#!/usr/bin/env python3
"""Architecture guardrails: fails if an #include breaks the dependency rules.

Rules (CLAUDE.md rule 5 and 6):
  * engine modules may only include modules they depend on (ALLOWED below);
  * public headers (engine/include) never include private headers (engine/src);
  * editor, player, cooker, projects and tests include only public headers
    ("stok/...") and their own files, never anything in engine/src.
samples/ is exempt: it is standalone pre-engine code (docs/decisions/003).

Usage: check_deps.py [--root DIR]   check the repository
       check_deps.py --self-test    run the built-in fixture tests
Exit code: 0 clean, 1 violations (printed as file:line: error: ...), 2 usage error.
"""
import argparse
import os
import re
import sys
import tempfile
from pathlib import Path

# module -> modules it may include (itself is always allowed). Keep in sync with CLAUDE.md rule 6.
ALLOWED = {
    "core": {"core"},
    "platform": {"core", "platform"},
    "gpu": {"core", "platform", "gpu"},
    "render": {"core", "platform", "gpu", "render"},  # the renderer never sees scene/ECS
    "asset": {"core", "platform", "gpu", "render", "asset"},  # decision 023; only editor/player/cooker use it
    "scene": {"core", "scene"},  # the ECS world, components, reflection, scene files; never the GPU (decision 026)
    "runtime": {"core", "platform", "gpu", "render", "asset", "scene", "anim", "physics", "audio", "nav", "game", "runtime"},  # glue (game: gameplay_glue connects the facade, decision 108): extraction, asset resolution (decision 026), model animation (054), physics bodies (067), navigation agents (075)
    "physics": {"core", "physics"},
    "audio": {"core", "audio"},
    "nav": {"core", "nav"},
    "anim": {"core", "anim"},
    "script": {"core", "script"},
    "game": {"core", "platform", "scene", "game"},  # game modules: loader, system registrar, the module API (decision 061)
}

# Vulkan stays inside the engine (decision 013/016): no public header and no client file includes these, and the way
# to Vulkan (gpu_device_impl.hpp, gpuInternal) is only for the gpu and render modules.
VULKAN_INCLUDE_RE = re.compile(r"(^|/)(vulkan|vma)/|(^|/)(vulkan[_.a-z0-9]*|volk|VkBootstrap|vk_mem_alloc)\.h")
INTERNAL_ACCESS_RE = re.compile(r"\bgpuInternal\s*\(|\bGpuInternalAccess\s*::")
INTERNAL_MODULES = {"gpu", "render"}
IMPL_HEADER = "gpu/gpu_device_impl.hpp"

PUBLIC_ROOT = Path("engine/include")  # headers live in PUBLIC_ROOT/stok/<module>/
PRIVATE_ROOT = Path("engine/src")  # mirrors the public layout without the stok/ prefix
CLIENT_DIRS = ["editor", "player", "cooker", "projects", "tests"]
SKIP_DIRS = {"build", "vcpkg_installed", ".git", ".cache", "third_party"}
SOURCE_EXTENSIONS = {".hpp", ".h", ".inl", ".cpp", ".cc", ".cxx", ".c"}
INCLUDE_RE = re.compile(r'^\s*#\s*include\s*([<"])([^>"]+)[>"]')


def source_files(root, directory):
    for path in sorted((root / directory).rglob("*")):
        if path.suffix in SOURCE_EXTENSIONS and not SKIP_DIRS & set(path.relative_to(root).parts):
            yield path


def includes(path):
    """Yield (line number, delimiter, include text) for every #include in the file."""
    for number, line in enumerate(path.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
        match = INCLUDE_RE.match(line)
        if match:
            yield number, match.group(1), match.group(2)


def module_of(root, path):
    """Return (module, is_public) for a file inside engine/include/stok or engine/src, else None."""
    for base, is_public in ((root / PUBLIC_ROOT / "stok", True), (root / PRIVATE_ROOT, False)):
        try:
            parts = path.relative_to(base).parts
        except ValueError:
            continue
        if parts == ("game.hpp",):
            return "game", is_public  # the umbrella header of game code (decision 117) belongs to the game module
        return (parts[0] if len(parts) > 1 else None), is_public
    return None


def resolve(root, source, text, search_dirs):
    """Return the existing file `text` refers to, searching next to `source` first, else None."""
    for directory in [source.parent, *search_dirs]:
        candidate = Path(os.path.normpath(directory / text))
        if candidate.is_file():
            return candidate
    return None


def vulkan_access_errors(path, allow_internal, allow_vulkan):
    """Errors for Vulkan headers and the private GPU access outside the places that may use them."""
    errors = []
    for number, line in enumerate(path.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
        code = line.split("//")[0]
        match = INCLUDE_RE.match(code)
        if match:
            text = match.group(2)
            if not allow_vulkan and VULKAN_INCLUDE_RE.search(text):
                errors.append((number, f'Vulkan header "{text}" outside engine/src (public engine headers and clients must stay Vulkan-free)'))
            if not allow_internal and text.endswith(IMPL_HEADER.split("/")[-1]):
                errors.append((number, f'"{text}" is private to the gpu and render modules'))
        elif not allow_internal and INTERNAL_ACCESS_RE.search(code):
            errors.append((number, "gpuInternal()/GpuInternalAccess are only for the gpu and render modules"))
    return errors


def check_engine_file(root, path):
    errors = []
    module, is_public = module_of(root, path)
    if module not in ALLOWED:
        where = "directly in the include/src root" if module is None else f"module '{module}'"
        return [(1, f"{where} is not in ALLOWED in tools/check_deps.py (add the module there)")]
    errors += vulkan_access_errors(path, module in INTERNAL_MODULES and not is_public, not is_public)
    for number, _, text in includes(path):
        if text.startswith("stok/"):
            parts = text.split("/")
            target, target_public = (parts[1] if len(parts) > 2 else None), True
        else:
            found = resolve(root, path, text, [root / PRIVATE_ROOT, root / PUBLIC_ROOT])
            info = module_of(root, found) if found else None
            if info is None:
                continue  # third-party or standard header
            target, target_public = info[0], info[1]
        if is_public and not target_public:
            errors.append((number, f'public header includes private header "{text}"'))
        elif target not in ALLOWED:
            errors.append((number, f'"{text}" is in unknown module "{target}"'))
        elif target not in ALLOWED[module]:
            allowed = ", ".join(sorted(ALLOWED[module]))
            errors.append((number, f'module "{module}" must not include module "{target}" '
                                   f'("{text}"); it may use: {allowed}'))
    return errors


# The game project's code (Task 8.6, decision 065): the gameplay facade, the module API, core and the reflection headers; nothing else of the engine.
GAME_PROJECT_DIR = "projects/fps_game"
GAME_PROJECT_ALLOWED = {"stok/game.hpp", "stok/game/entity.hpp", "stok/game/behaviour.hpp", "stok/game/module_parts.hpp", "stok/game/gameplay.hpp", "stok/game/game_module.hpp", "stok/scene/reflection.hpp", "stok/scene/data_reflection.hpp",
                        "stok/scene/world.hpp", "stok/scene/components.hpp"}


def game_project_errors(root, path):
    relative = path.relative_to(root).as_posix()
    if not relative.startswith(GAME_PROJECT_DIR + "/"):
        return []
    return [(number, f'"{text}": the game project may include only the gameplay facade, the module API, core and reflection headers')
            for number, _, text in includes(path)
            if text.startswith("stok/") and not text.startswith("stok/core/") and text not in GAME_PROJECT_ALLOWED]


def check_client_file(root, path):
    errors = vulkan_access_errors(path, False, False) + game_project_errors(root, path)
    ancestors = [p for p in path.parents if root in p.parents]  # up to, not including, the repo root
    for number, _, text in includes(path):
        if text.startswith("stok/"):
            if not (root / PUBLIC_ROOT / text).is_file():
                errors.append((number, f'"{text}" is not a public header (engine/include/{text} does not exist)'))
            continue
        found = resolve(root, path, text, [*ancestors, root / PRIVATE_ROOT])
        if found and (root / PRIVATE_ROOT) in found.parents:
            errors.append((number, f'private engine header "{text}" (only "stok/..." headers are public)'))
    return errors


def check_repository(root):
    """Return a list of (file, line, message) and the number of files checked."""
    violations, checked = [], 0
    for directory, check in [("engine/include", check_engine_file), ("engine/src", check_engine_file),
                             *[(d, check_client_file) for d in CLIENT_DIRS]]:
        for path in source_files(root, directory):
            checked += 1
            for number, message in check(root, path):
                violations.append((path.relative_to(root).as_posix(), number, message))
    return violations, checked


def run(root):
    violations, checked = check_repository(root)
    for file, line, message in violations:
        print(f"{file}:{line}: error: {message}")
    if violations:
        print(f"FAILED: {len(violations)} violation(s) in {checked} files checked")
        return 1
    print(f"OK: {checked} files checked, no dependency violations")
    return 0


# --- self test -------------------------------------------------------------------------------

SELF_TEST_FILES = {  # fixture tree shared by all cases
    "engine/include/stok/core/ok.hpp": "",
    "engine/include/stok/render/ok.hpp": "",
    "engine/include/stok/scene/ok.hpp": "",
    "engine/include/stok/scene/world.hpp": "",
    "engine/include/stok/game/gameplay.hpp": "",
    "engine/include/stok/render/ok.hpp": "",
    "engine/src/core/secret.hpp": "",
    "engine/src/scene/b.hpp": "",
    "engine/src/gpu/gpu_device_impl.hpp": "",
}

# name -> (file to add, content, expected number of violations)
SELF_TEST_CASES = {
    "core includes core": ("engine/src/core/a.cpp", '#include "stok/core/ok.hpp"\n', 0),
    "core includes private mirror": ("engine/src/core/a.cpp", '#include "core/secret.hpp"\n', 0),
    "render includes core": ("engine/src/render/a.cpp", '#include "stok/core/ok.hpp"\n', 0),
    "core includes render": ("engine/src/core/a.cpp", '#include "stok/render/ok.hpp"\n', 1),
    "asset includes render": ("engine/src/asset/a.cpp", '#include "stok/render/ok.hpp"\n#include "stok/core/ok.hpp"\n', 0),
    "render includes asset": ("engine/src/render/a.cpp", '#include "stok/asset/ok.hpp"\n', 1),
    "asset includes scene": ("engine/src/asset/a.cpp", '#include "stok/scene/ok.hpp"\n', 1),
    "render includes scene": ("engine/src/render/a.cpp", '#include <stok/scene/ok.hpp>\n', 1),
    "scene includes physics": ("engine/src/scene/a.cpp", '#include "stok/physics/x.hpp"\n', 1),
    "runtime includes physics": ("engine/src/runtime/a.cpp", '#include "stok/physics/x.hpp"\n', 0),
    "runtime includes game": ("engine/src/runtime/a.cpp", '#include "stok/game/x.hpp"\n', 0),
    "game includes runtime": ("engine/src/game/a.cpp", '#include "stok/runtime/x.hpp"\n', 1),
    "runtime includes nav": ("engine/src/runtime/a.cpp", '#include "stok/nav/x.hpp"\n', 0),
    "physics includes runtime": ("engine/src/physics/a.cpp", '#include "stok/runtime/x.hpp"\n', 1),
    "scene includes core": ("engine/src/scene/a.cpp", '#include "stok/core/ok.hpp"\n', 0),
    "render includes scene private mirror": ("engine/src/render/a.cpp", '#include "scene/b.hpp"\n#include "../scene/b.hpp"\n', 2),
    "public header includes private": ("engine/include/stok/core/a.hpp", '#include "../../../src/core/secret.hpp"\n', 1),
    "unknown module": ("engine/src/mystery/a.cpp", '#include "stok/core/ok.hpp"\n', 1),
    "third party and std ignored": ("engine/src/core/a.cpp", '#include <vector>\n#include "imgui.h"\n', 0),
    "player uses public header": ("player/src/a.cpp", '#include "stok/core/ok.hpp"\n#include <vector>\n', 0),
    "player includes private by path": ("player/src/a.cpp", '#include "../../engine/src/core/secret.hpp"\n', 1),
    "player includes private by name": ("player/src/a.cpp", '#include "core/secret.hpp"\n', 1),
    "player includes missing public": ("player/src/a.cpp", '#include <stok/core/missing.hpp>\n', 1),
    "project includes private": ("projects/g/source/a.cpp", '#include "../../../engine/src/core/secret.hpp"\n', 1),
    "public header includes vulkan": ("engine/include/stok/gpu/a.hpp", '#include <vulkan/vulkan.h>\n', 1),
    "public header includes volk": ("engine/include/stok/gpu/a.hpp", '#include <volk.h>\n', 1),
    "public header includes vma": ("engine/include/stok/gpu/a.hpp", '#include <vma/vk_mem_alloc.h>\n', 1),
    "gpu source includes vulkan": ("engine/src/gpu/a.cpp", '#include <volk.h>\n#include <vulkan/vulkan.h>\n', 0),
    "player includes vulkan": ("player/src/a.cpp", '#include <vulkan/vulkan.h>\n', 1),
    "render uses gpuInternal": ("engine/src/render/a.cpp", '#include "gpu/gpu_device_impl.hpp"\nauto &x = gpuInternal(device);\n', 0),
    "gpu uses gpuInternal": ("engine/src/gpu/a.cpp", 'auto &x = gpuInternal(device);\n', 0),
    "core must not include the gpu impl": ("engine/src/core/a.cpp", '#include "gpu/gpu_device_impl.hpp"\n', 2),
    "player calls gpuInternal": ("player/src/a.cpp", 'auto &x = gpuInternal(device);\n', 1),
    "gpuInternal in a comment is fine": ("player/src/a.cpp", '// see gpuInternal(device)\n', 0),
    "game project uses the facade and core": ("projects/fps_game/code/src/a.cpp", '#include "stok/game/gameplay.hpp"\n#include "stok/core/ok.hpp"\n#include "stok/scene/world.hpp"\n', 0),
    "game project includes another engine module": ("projects/fps_game/code/src/a.cpp", '#include "stok/render/ok.hpp"\n#include "stok/scene/ok.hpp"\n', 2),
    "other projects are not limited": ("projects/other/a.cpp", '#include "stok/render/ok.hpp"\n', 0),
    "samples are exempt": ("samples/s/a.cpp", '#include "../../engine/src/core/secret.hpp"\n', 0),
}


def self_test():
    failures = 0
    for name, (file, content, expected) in SELF_TEST_CASES.items():
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            for path, text in {**SELF_TEST_FILES, file: content}.items():
                (root / path).parent.mkdir(parents=True, exist_ok=True)
                (root / path).write_text(text)
            violations, _ = check_repository(root)
            # the fixture files themselves are always clean, so every violation belongs to `file`
            ok = len(violations) == expected
            failures += not ok
            print(f"{'PASS' if ok else 'FAIL'}: {name} (expected {expected}, got {len(violations)})")
            if not ok:
                for item in violations:
                    print("   ", item)
    print(f"{'ALL PASSED' if not failures else str(failures) + ' FAILED'}: {len(SELF_TEST_CASES)} cases")
    return 1 if failures else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parent.parent)
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args()
    if args.self_test:
        return self_test()
    if not (args.root / PUBLIC_ROOT).is_dir():
        print(f"error: {args.root / PUBLIC_ROOT} not found; pass --root <repository>", file=sys.stderr)
        return 2
    return run(args.root.resolve())


if __name__ == "__main__":
    sys.exit(main())
