# Third-party notices

Every library is listed here the day it is added (see docs/CONVENTIONS.md, "Adding a library").
Versions are the ones installed by vcpkg for the baseline pinned in `vcpkg.json`; license texts are in
`build/<preset>/vcpkg_installed/x64-windows/share/<port>/copyright`.

| Library | Version | License | Used by | Shipped in the player? |
|---|---|---|---|---|
| [nlohmann/json](https://github.com/nlohmann/json) | 3.12.0 | MIT | engine (private): stats, input scripts, project files; tests | yes |
| [spdlog](https://github.com/gabime/spdlog) | 1.17.0 | MIT | engine (private): logging backend | yes |
| [{fmt}](https://github.com/fmtlib/fmt) | 12.2.0 | MIT (fmt license) | spdlog dependency | yes |
| [SDL3](https://libsdl.org/) | 3.4.18 | zlib | engine (private): windows and events (`platform` module); built with the vcpkg `vulkan` feature for Vulkan window surfaces | yes (`SDL3.dll`) |
| [enkiTS](https://github.com/dougbinks/enkiTS) | 1.12 | zlib | engine (private): the thread pool behind `JobSystem` | yes (`enkiTS.dll`) |
| [Tracy](https://github.com/wolfpld/tracy) (client) | 0.14.1 | BSD 3-clause | engine (public, optional `STOK_TRACY`): profiling zones | development builds only (off in `release`) |
| [stb](https://github.com/nothings/stb) (`stb_image`, `stb_image_write`) | 2026-08-02 port | MIT or public domain | engine (private): PNG read/write for screenshots and golden images; `stok_importers` (private, its own static copy): decoding png/jpg/tga/hdr sources | yes |
| [xxHash](https://github.com/Cyan4973/xxHash) | 0.8.4 | BSD 2-clause (library) | engine (private): XXH3 content hashes of source assets (`asset` module) | yes |
| [fastgltf](https://github.com/spnda/fastgltf) | 0.9.1 | MIT | `stok_importers` / `stok_cooker` only: glTF parsing (brings simdjson, Apache 2.0) | no |
| [meshoptimizer](https://github.com/zeux/meshoptimizer) | 1.3 | MIT | `stok_importers` / `stok_cooker` only: vertex cache / overdraw / fetch optimisation and LOD simplification | no |
| [DirectXTex](https://github.com/microsoft/DirectXTex) | 2026-05-07 | MIT | `stok_importers` / `stok_cooker` only: mip chains and BC1-BC7 compression of textures (brings DirectXMath, MIT) | no |
| [doctest](https://github.com/doctest/doctest) | 2.5.3 | MIT | tests only | no |
| [GLFW](https://www.glfw.org/) | 3.5.1 | zlib/libpng-style license | `samples/hello_triangle` only | no |
| [Dear ImGui](https://github.com/ocornut/imgui) | 1.92.9 | MIT | engine (public link: windows are built with `ImGui::` calls), UI overlay in `renderer.cpp` | yes (static) |
| [EnTT](https://github.com/skypjack/entt) | 4.0.0 | MIT | engine (public: `entt::registry` in `stok/scene/world.hpp`) | no (header-only) |
| [GLM](https://github.com/g-truc/glm) | 1.0.3 | Happy Bunny License or MIT | engine (public: `glm::mat4` in `stok/render/camera.hpp`), also `samples/hello_triangle` | no (header-only) |
| [FidelityFX FSR 1](https://github.com/GPUOpen-Effects/FidelityFX-FSR) | 1.0.2 (port) | MIT, Copyright (c) 2021 Advanced Micro Devices, Inc. | engine (private): EASU upscaling and RCAS sharpening ported to Slang in `shaders/fsr.slang` (license text at the top of the file) | yes (compiled shader) |

## Test content (downloaded on demand, never committed or redistributed)

| Content | Source | License | Used by |
|---|---|---|---|
| Sponza (Crytek Sponza by Frank Meinl, glTF conversion) | [KhronosGroup/glTF-Sample-Assets](https://github.com/KhronosGroup/glTF-Sample-Assets) `Models/Sponza`, commit 15cd02d304e54cb42a4db4eefe719f76190f4b68, fetched by `tools/fetch_test_assets.py` into the git-ignored `test_assets/external/` | CC BY 3.0 (credit: Frank Meinl, Crytek; glTF conversion by Khronos / Morgan McGuire) | ctest `golden_sponza` (Task 3.8); the golden images in `tests/golden/sponza_*` are renderings of it |
| NormalTangentTest (mesh and textures by Ed Mackey, Analytical Graphics, Inc.) | [KhronosGroup/glTF-Sample-Assets](https://github.com/KhronosGroup/glTF-Sample-Assets) `Models/NormalTangentTest`, commit 15cd02d304e54cb42a4db4eefe719f76190f4b68, fetched by `tools/fetch_test_assets.py` into the git-ignored `test_assets/external/` | CC BY 4.0 as stated in the glTF file (the Khronos README says CC0; the stricter one is honoured; credit: Ed Mackey, Analytical Graphics, Inc.) | ctest `golden_normal_tangent` (Task 5.2); the golden image `tests/golden/normal_tangent_*` is a rendering of it |
| KayKit Dungeon Remastered 1.0 (29 files: walls, floors, stairs, props) by Kay Lousberg | [KayKit-Game-Assets/KayKit-Dungeon-Remastered-1.0](https://github.com/KayKit-Game-Assets/KayKit-Dungeon-Remastered-1.0), commit b0ca9bd96a8072ab36a3a5464f00ed1e06a16d07, fetched into `test_assets/external/cc0_dungeon` | CC0 1.0 (credit welcome, not required: Kay Lousberg, www.kaylousberg.com) | Phase 9 level art (decision 066), ctest `cc0_assets` |
| KayKit Character Pack Skeletons 1.0 (`Skeleton_Minion.glb`, crossbow, texture) by Kay Lousberg | [KayKit-Game-Assets/KayKit-Character-Pack-Skeletons-1.0](https://github.com/KayKit-Game-Assets/KayKit-Character-Pack-Skeletons-1.0), commit 15b62b9bad122f72926c10fb14d622c73819fa54, fetched into `test_assets/external/cc0_skeletons` | CC0 1.0 (credit welcome, not required: Kay Lousberg) | Phase 9 enemy (rigged, 95 clips), ctest `cc0_assets` |
| Kenney Starter Kit FPS: models, sprites, sounds | [KenneyNL/Starter-Kit-FPS](https://github.com/KenneyNL/Starter-Kit-FPS), commit 185fd2326d74a5cf858cffc616f87cf9696f9cc0, fetched into `test_assets/external/cc0_fps_kit` (the kit's code is MIT and not used) | CC0 1.0 (stated in the kit's README) | Phase 9 weapon, HUD sprites, sounds, ctest `cc0_assets` |
| Lilita One font by Juan Montoreano (in the Kenney kit) | same commit, `fonts/lilita_one_regular.ttf` | SIL Open Font License 1.1 (`fonts/license.txt`; ship the licence with the font, do not sell the font alone) | Phase 9 UI font |

## Tools (not redistributed)

| Tool | Version | Use |
|---|---|---|
| LunarG Vulkan SDK (Vulkan headers and loader, validation layers, `glslc`, `slangc`, `spirv-val`) | 1.4.363.0 | build and development; `slangc` compiles `shaders/*.slang` |
| Visual Studio 2022 (MSVC 19.44, CMake, Ninja, vcpkg) | see docs/ENVIRONMENT.md | build |
