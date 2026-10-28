# 122 One-command SDK

Status: accepted (Task H5)

- Options `STOK_BUILD_TESTS` and `STOK_BUILD_PROJECTS` (default ON) leave out `tests/` and the fps_game module; preset `sdk` = release with both OFF, in its own `build/sdk`, so it stays incremental.
- `tools/make_sdk.py [--out DIR] [--zip] [--fresh]` loads the VS environment itself (vswhere), runs configure, build, install and prints the time per step. Clean: 223 s (release builds 272 object files, sdk 147); nothing changed: 21 s.
- `tests/sdk_scenario.py` takes any build dir and passes on `build/sdk`.
