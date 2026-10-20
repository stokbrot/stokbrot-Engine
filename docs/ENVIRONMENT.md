# Development environment

Produced by Task 0.1 on 2026-10-20. Every section below contains the command that was run
and its real output (trimmed only where marked `...`). Re-run these probes when the machine
or toolchain changes.

**Target platform: Windows 11 x64 is the primary development and target platform.**
The task pack was written assuming a Linux sandbox; that assumption does not apply here.

## Summary

| Capability | Status | Notes |
|---|---|---|
| OS | OK | Windows 11 Pro 10.0.26200 |
| C++ compiler | OK | MSVC 19.44 (toolset 14.44.35207), VS 2022 Community. No clang/clang-cl/gcc. |
| C++20 | OK | Compiles `<format>`, `<ranges>`, concepts. `__cplusplus` reports 199711 unless `/Zc:__cplusplus` is set. |
| CMake | OK | 3.31.6 (bundled with VS) |
| Ninja | OK | 1.12.1 (bundled with VS) |
| vcpkg | OK | VS-bundled, version 2025-11-19. `VCPKG_ROOT` not set; manifest mode only. |
| Network: GitHub / vcpkg | OK | github.com, raw/codeload.githubusercontent, vcpkg.io reachable; `git ls-remote` works |
| Vulkan runtime | OK | Loader 1.4.363 |
| Vulkan device | Real GPU only | NVIDIA RTX 3060 Ti, Vulkan 1.4.341, driver 610.88. **No software ICD** (lavapipe/SwiftShader). |
| Vulkan SDK | OK | 1.4.363.0 at `D:\VulkanSDK` (`VULKAN_SDK` set) |
| Validation layer | OK | `VK_LAYER_KHRONOS_validation` 1.4.363, also sync2/profiles/api_dump/crash_diagnostic |
| glslc | OK | shaderc v2026.4 |
| slangc | OK | 2026.17-25-gc7954ebd1 (SDK `Bin`) |
| spirv-val | OK | SDK `Bin` |
| Python | OK | 3.14.0 (for `tools/check_deps.py`, Task 0.4) |
| git | OK | 2.51.1 |
| ASan | OK | MSVC `/fsanitize=address` detects heap-buffer-overflow |
| UBSan | Unsupported | MSVC ignores `/fsanitize=undefined` (D9002) |
| TSan | Unsupported | MSVC ignores `/fsanitize=thread` (D9002); no clang installed |
| RenderDoc | Missing | Not installed |
| Tracy profiler GUI | Missing | Not installed (the client library will come from vcpkg) |

## Implications for the task list

- **All Vulkan tasks run on the real RTX 3060 Ti.** There is no software device, so "headless"
  means "no window/swapchain", not "no GPU". Golden images are produced by the NVIDIA driver;
  they may differ slightly on other GPUs. Installing SwiftShader or Mesa lavapipe would give a
  deterministic CPU device for golden tests; decide before Task 2.4.
- **TSan acceptance (1.6, 3.6, 10.6) cannot run on this machine.** Options: install LLVM/clang-cl
  (TSan is still not supported on Windows), run TSan in a Linux CI job, or mark those checks 🧑.
- **UBSan is unavailable** with MSVC. ASan works and covers 2.13.
- **Builds must run inside a VS developer environment** (vcvars64) so `cl`, `ninja` and `vcpkg`
  are on PATH. The CMake presets (Task 0.2) should use the VS-bundled vcpkg toolchain or set
  `VCPKG_ROOT`.
- **Add `/Zc:__cplusplus`** (and `/permissive-`, `/utf-8`) to own targets.
- **Implicit Vulkan layers are installed** (Epic Online Services overlay, Steam overlay, Steam
  Fossilize). They can add noise to validation output or change behaviour; the engine should
  set `VK_LOADER_LAYERS_DISABLE` / `DISABLE_*` env vars in tests if they cause problems.
- **RenderDoc** must be installed before the Phase 2 human gate.
- The Windows build is the primary build. Linux checks (Task 8.4) become CI or 🧑 tasks.

---

## Raw output

### OS and hardware

```
PS> Get-CimInstance Win32_OperatingSystem / Win32_Processor / Win32_VideoController
OS: Microsoft Windows 11 Pro 10.0.26200 build 26200
CPU: AMD Ryzen 5 3600 6-Core Processor               (6 cores / 12 threads)
RAM: 31.9 GB
GPU: Meta Virtual Monitor | driver 15.52.32.370
GPU: NVIDIA GeForce RTX 3060 Ti | driver 32.0.16.1088
```

### Tools on PATH (plain PowerShell, no VS dev environment)

```
cl            NOT FOUND on PATH
clang         NOT FOUND on PATH
clang-cl      NOT FOUND on PATH
g++           NOT FOUND on PATH
cmake         C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe
ninja         NOT FOUND on PATH
git           C:\Program Files\Git\cmd\git.exe
python        C:\Program Files\Python314\python.exe
py            C:\WINDOWS\py.exe
vcpkg         NOT FOUND on PATH
vulkaninfo    C:\WINDOWS\system32\vulkaninfo.exe
glslc         D:\VulkanSDK\Bin\glslc.exe
slangc        D:\VulkanSDK\Bin\slangc.exe
spirv-val     D:\VulkanSDK\Bin\spirv-val.exe
renderdoccmd  NOT FOUND on PATH
VULKAN_SDK=D:\VulkanSDK
VCPKG_ROOT=
```

### Visual Studio

```
PS> Get-ChildItem "C:\Program Files\Microsoft Visual Studio" ...
C:\Program Files\Microsoft Visual Studio\2022
  Community
MSVC toolset: 14.44.35207
VS clang-cl present: False
VS ninja: C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe
VS bundled vcpkg present: True
```

Note: `vswhere -all -products *` printed only its banner and no installations.

### Toolchain versions (inside `vcvars64.bat`)

```
=== cl ===
Microsoft (R) C/C++ Optimizing Compiler Version 19.44.35227 for x64
=== cmake ===
cmake version 3.31.6-msvc6
=== ninja ===
1.12.1
=== vcpkg ===
C:\Program Files\Microsoft Visual Studio\2022\Community\VC\vcpkg\vcpkg.exe
vcpkg package management program version 2025-11-19-da1f056dc0775ac651bea7e3fbbf4066146a55f3
=== git ===
git version 2.51.1.windows.1
=== python ===
Python 3.14.0
```

### C++20 and sanitizers (MSVC)

```
=== C++20 test: cl /std:c++20 ===
C++20 OK, __cplusplus=199711, _MSVC_LANG=202002, sum=12
=== ASan test: cl /fsanitize=address, expect heap-buffer-overflow ===
==16588==ERROR: AddressSanitizer: heap-buffer-overflow on address 0x1251a03a01e4 at pc 0x7ff681d910dc bp 0x00dc724ff7f0 sp 0x00dc724ff7f8
SUMMARY: AddressSanitizer: heap-buffer-overflow ...\scratchpad\san\asan.cpp:2 in main
=== cl /fsanitize=undefined ===
cl : Command line warning D9002 : ignoring unknown option '/fsanitize=undefined'
=== cl /fsanitize=thread ===
cl : Command line warning D9002 : ignoring unknown option '/fsanitize=thread'
```

### Network

```
$ curl -s -o /dev/null -I --max-time 10 -w '%{http_code} %{time_total}s' <url>
https://github.com                       200 0.073189s
https://raw.githubusercontent.com        301 0.172029s
https://codeload.github.com              301 0.212379s
https://objects.githubusercontent.com    404 0.067324s   (host reachable; 404 is the bare root)
https://vcpkg.io                         200 0.565429s
https://www.nuget.org                    200 0.500979s
https://pypi.org                         200 0.101862s

$ git ls-remote https://github.com/microsoft/vcpkg.git HEAD
469a0504e4a6ebf6173d1c0f51a7fa34c382fd43	HEAD
```

### Vulkan

```
PS> vulkaninfo --summary
Vulkan Instance Version: 1.4.363

Instance Extensions: count = 20
VK_EXT_debug_report, VK_EXT_debug_utils, VK_EXT_direct_mode_display, VK_EXT_surface_maintenance1,
VK_EXT_swapchain_colorspace, VK_KHR_device_group_creation, VK_KHR_display,
VK_KHR_external_fence_capabilities, VK_KHR_external_memory_capabilities,
VK_KHR_external_semaphore_capabilities, VK_KHR_get_display_properties2,
VK_KHR_get_physical_device_properties2, VK_KHR_get_surface_capabilities2,
VK_KHR_portability_enumeration, VK_KHR_surface, VK_KHR_surface_maintenance1,
VK_KHR_surface_protected_capabilities, VK_KHR_win32_surface, VK_LUNARG_direct_driver_loading,
VK_NV_external_memory_capabilities

Instance Layers: count = 15
VK_LAYER_EOS_Overlay                Vulkan overlay layer for Epic Online Services   1.2.136
VK_LAYER_KHRONOS_profiles           Khronos Profiles layer                          1.4.363
VK_LAYER_KHRONOS_shader_object      Khronos Shader object layer                     1.4.363
VK_LAYER_KHRONOS_synchronization2   Khronos Synchronization2 layer                  1.4.363
VK_LAYER_KHRONOS_validation         Khronos Validation Layer                        1.4.363
VK_LAYER_LUNARG_api_dump            LunarG API dump layer                           1.4.363
VK_LAYER_LUNARG_crash_diagnostic    Crash Diagnostic Layer ...                      1.4.360
VK_LAYER_LUNARG_gfxreconstruct      GFXReconstruct Capture Layer Version 1.0.5      1.4.363
VK_LAYER_LUNARG_monitor             Execution Monitoring Layer                      1.4.363
VK_LAYER_LUNARG_screenshot          LunarG image capture layer                      1.4.363
VK_LAYER_NV_optimus                 NVIDIA Optimus layer                            1.4.341
VK_LAYER_NV_present                 NVIDIA Presentation Layer                       1.4.341
VK_LAYER_ROCKSTAR_GAMES_social_club Rockstar Games Social Club Layer                1.0.70
VK_LAYER_VALVE_steam_fossilize      Steam Pipeline Caching Layer                    1.4.303
VK_LAYER_VALVE_steam_overlay        Steam Overlay Layer                             1.3.207

Devices:
GPU0:
	apiVersion         = 1.4.341
	driverVersion      = 610.88.0.0
	vendorID           = 0x10de
	deviceID           = 0x2486
	deviceType         = PHYSICAL_DEVICE_TYPE_DISCRETE_GPU
	deviceName         = NVIDIA GeForce RTX 3060 Ti
	driverID           = DRIVER_ID_NVIDIA_PROPRIETARY
	driverName         = NVIDIA
	driverInfo         = 610.88
	conformanceVersion = 1.4.3.3
```

```
PS> glslc --version
shaderc v2026.4 v2026.4
spirv-tools v2026.4 v2022.4-1347-gef96ed76
glslang 11.1.0-1566-ge1b562a8
Target: SPIR-V 1.0

PS> slangc -version
2026.17-25-gc7954ebd1

PS> Get-Content D:\VulkanSDK\*.txt   (installer log)
[0] Arguments: C:\Users\Jakob\Downloads\vulkansdk-windows-X64-1.4.363.0.exe

Implicit layers (HKLM\SOFTWARE\Khronos\Vulkan\ImplicitLayers):
C:\Program Files (x86)\Epic Games\Epic Online Services\managedArtifacts\...\EOSOverlayVkLayer-Win64.json
D:\steam\SteamOverlayVulkanLayer64.json
D:\steam\SteamFossilizeVulkanLayer64.json
```

### Profiling / capture tools

```
C:\Program Files\RenderDoc\renderdoccmd.exe: False
C:\Program Files\RenderDoc\qrenderdoc.exe: False
(no Tracy / RenderDoc / Nsight folders under Program Files or %LOCALAPPDATA%\Programs)
```
