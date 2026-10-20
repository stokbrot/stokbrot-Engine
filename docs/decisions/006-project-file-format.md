# 006 — Project file format and version rule

Decision: `<name>.stokproj` is JSON with required `name`, `engineVersion`, `startScene` and optional `settings` (flat bool/number/string values). Engine 0.x: project `major.minor` must equal the engine's (patch ignored); from 1.0: same major, project minor <= engine minor.
Why: formats change between 0.x minors without migration code; this makes a mismatch an explicit error instead of silent breakage.
Consequence: bump the engine's minor version (CMake `project(VERSION)`) whenever a file format changes, and update the sandbox and fps_game project files; resolve() is a plain path check, not the VFS (Task 1.3), and does not follow symlinks.
