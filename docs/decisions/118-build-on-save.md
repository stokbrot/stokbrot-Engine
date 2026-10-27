# 118 Build on save

Status: accepted (Task G2)

- The editor polls `code/src/*.cpp|hpp|h` and `code/CMakeLists.txt` (path, size, mtime) every 0.5 s; 0.7 s after the last change it starts the build of decision 116, one queued rebuild if files change while a build runs. The reload after a good build is the existing one (skipped while Play runs).
- cvar `editor.code.auto_build` (default on). A project with `code/` but no built module starts its first build when it opens (an info line instead of the "module does not exist" error). Ctrl+B stays.
- The build script passes `-DCMAKE_EXPORT_COMPILE_COMMANDS=ON`; the game_code template's `code/.vscode/settings.json` points the C++ extensions at `code/build/compile_commands.json`, so `self.` completes with the engine API.
- Stat `editor.code.auto_builds`; `--test-do touch_code:<file under code/>` and `cvar:name=value` drive it in editor_smoke.
