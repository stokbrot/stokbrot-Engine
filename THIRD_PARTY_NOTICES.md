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
| [stb](https://github.com/nothings/stb) (`stb_image`, `stb_image_write`) | 2026-08-02 port | MIT or public domain | engine (private): PNG read/write for screenshots and golden images | yes |
| [doctest](https://github.com/doctest/doctest) | 2.5.3 | MIT | tests only | no |
| [GLFW](https://www.glfw.org/) | 3.5.1 | zlib/libpng-style license | `samples/hello_triangle` only | no |
| [Dear ImGui](https://github.com/ocornut/imgui) | 1.92.9 | MIT | engine (public link: windows are built with `ImGui::` calls), UI overlay in `renderer.cpp` | yes (static) |
| [GLM](https://github.com/g-truc/glm) | 1.0.3 | Happy Bunny License or MIT | engine (public: `glm::mat4` in `stok/render/camera.hpp`), also `samples/hello_triangle` | no (header-only) |

## Tools (not redistributed)

| Tool | Version | Use |
|---|---|---|
| LunarG Vulkan SDK (Vulkan headers and loader, validation layers, `glslc`, `slangc`, `spirv-val`) | 1.4.363.0 | build and development; `slangc` compiles `shaders/*.slang` |
| Visual Studio 2022 (MSVC 19.44, CMake, Ninja, vcpkg) | see docs/ENVIRONMENT.md | build |
