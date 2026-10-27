# 113 Export: pak, zip, read-only folder

Status: accepted (Task 12.2)

- `stok_cooker export` writes `game/<name>.stokproj` + `game/<name>.stokpak` (engine assets, runtime folders and cooked assets inside); only exe, DLLs, module and the project file stay loose. `--zip` adds `<out>.zip` with Windows' `tar.exe` (no new dependency; missing tar is a warning).
- The MSVC runtime DLLs are copied app-local, so a clean PC needs no redistributable.
- The player runs from a read-only folder: user and cache directories fall back to writable locations, and the module copy for hot reload goes under the writable cache instead of the project folder.
