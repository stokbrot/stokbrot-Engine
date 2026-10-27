# 110 Phase 12 plan: shipping

Status: accepted (Task 12.0)

- User decisions (2026-10-27): one `.stokpak` holds everything the game reads (cooked assets, scenes, ui, data, config, sounds, lightmap sidecars); only the exe, the DLLs, the game module and the `.stokproj` stay loose. No compression in format v1 (a later version may add it behind a per-entry flag). Crash reports stay local: minidump + last log lines in `user://crashes`, a message box, no upload. Shipping = the export folder plus a `.zip` of it (Windows' built-in `tar.exe`), runnable from a read-only folder; no installer.
- Order: 12.0 plan, 12.3 crash reports first (small, and an uncaught C++ exception currently dies without a trace), then 12.1a pak format + VFS mount, 12.1b runtime reads only through the VFS, 12.2 export with pak/zip/editor button, 12.4 SDK (`find_package(Stokbrot)`, target `stok::engine`), 12.5 phase end. Loose folders win over a pak at the same scheme, so a patch can be a loose file.
- The `Task 12.x` comments in `editor/src` from the first editor round (decisions 099, 101) are renamed to "Editor round 1" so they do not collide with these task numbers.
