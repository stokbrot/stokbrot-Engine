# Stokbrot Engine

A 3D game engine I'm building from scratch in C++20 on top of Vulkan 1.3. It comes with an editor, you write your game logic in C++, and it only targets Windows for now.

It started as "how far can I get without a big framework" and kept growing. Today you can open the editor, build a level, attach code to entities, press Play and ship the result as a zip.

## What's in it

- **Renderer:** Vulkan with a render graph, PBR, cascaded shadows, clustered lights, decals, GPU particles, ambient occlusion, reflection probes, SSR, baked lightmaps, fog, TAA/FSR1, color grading, depth of field, motion blur and quality presets.
- **Editor:** scene view with gizmos, multi-select and copy/paste, prefabs, material editor, asset browser, console with live cvars, stats and a profiler panel.
- **Gameplay:** Jolt physics and a character controller, animation (state machines, blend spaces, root motion, IK, ragdolls), 3D audio with reverb zones, navmesh and pathfinding, RmlUi menus, localization, input actions and save games.
- **Game code:** plain C++ in a module that hot-reloads while the game runs. There is no scripting language (see decision 059).
- **Assets and shipping:** a cooker turns source files into `.stok` assets, `.stokpak` archives and a one-command export to a zip. Crash reports include minidumps.

Libraries: SDL3, EnTT, Jolt, GLM, RmlUi, Tracy and a few more, all pinned in [vcpkg.json](vcpkg.json) and listed in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## Just want to make a game?

Grab the SDK from the Releases page (or build it yourself, below), extract the zip and start `Stokbrot Engine.exe`. The editor opens and lets you create a project.

The manual walks through everything from there: [docs/manual/Stokbrot_Engine_Manual.pdf](docs/manual/Stokbrot_Engine_Manual.pdf). [docs/SDK.md](docs/SDK.md) is the short version.

## Building the engine

You need Windows 11, Visual Studio 2022 with the C++ tools, CMake, Ninja and a GPU with Vulkan 1.3. Run this in a "Developer PowerShell for VS 2022":

    cmake --preset dev
    cmake --build --preset dev
    build\dev\bin\stok_editor.exe

Other presets are `debug` (ASan) and `release`. To make the SDK:

    python tools/make_sdk.py --out C:\stokbrot-sdk --zip

Tests: `ctest --preset dev -L fast`. Windows, MSVC and an RTX 3060 Ti are the only setup it has been tested on.

## Where things are

| Folder | What |
|---|---|
| `engine/` | the engine library, public headers in `engine/include/stok/` |
| `editor/`, `player/`, `cooker/` | the three executables |
| `launcher/` | `Stokbrot Engine.exe`, the double-click entry at the root of the SDK |
| `resources/` | the app icon (`tools/make_icon.py` rebuilds it) |
| `projects/` | example projects (`sandbox`, `fps_game`, `showcase`) |
| `shaders/` | Slang shaders |
| `tests/` | unit tests, smoke tests, golden images |
| `docs/` | architecture, conventions, decisions, editor guide, the manual |

Start with [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) if you want to work on the engine itself.

## Status

Version 0.2.0. All planned feature phases are done and the automated tests pass, but some things still need a human to look at them (how the effects look, how the audio sounds, whether the manual makes sense). Those are tracked in [docs/HUMAN_CHECKS.md](docs/HUMAN_CHECKS.md). Expect rough edges, and no Linux or macOS support.

There is no license file yet, so all rights are reserved until one is added.
