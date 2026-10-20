# 004 — Presets, Ninja + MSVC, VS-bundled vcpkg

Decision: presets `debug` (Debug + ASan), `dev` (RelWithDebInfo + `STOK_DEVELOPMENT`), `release`; output in `build/<preset>/bin`.
vcpkg is the VS-bundled one via `$env{VCPKG_ROOT}` (set by the VS dev shell); baseline pinned in vcpkg.json.
Builds therefore must run in a VS developer shell; ASan builds copy `clang_rt.asan_dynamic-x86_64.dll` next to each exe.
