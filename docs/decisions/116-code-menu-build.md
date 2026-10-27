# 116 Code menu and in-editor build

Status: accepted (Task U7)

- Code > New Component (name + fields) writes `code/src/<name>.cpp`; Code > Build Code (Ctrl+B) runs a generated `code/build/stok_build.cmd` (vcvars64 found through vswhere, cmake configure once, `cmake --build`) as a child process (`PlayerProcess`), output in the Console.
- Compiler lines (MSVC/GNU) are parsed to file and line: a double click in the Console opens the file (VS Code when `code` is on PATH, else the default program).
- The build needs an installed SDK next to the editor (`lib/cmake/Stokbrot`); the dev build says so instead of building. After a good build the editor reloads the module through `GameModuleHost::reload` while stopped; component values survive through reflection.
