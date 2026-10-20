# 010 — VFS: strict paths, folder mounts with priorities, `--user-dir`

Decision: virtual paths are validated by one parser (no `..` at all, no `:`/backslash/leading slash, no trailing dot or space, no Windows device names), mounts are real folders ordered by priority, and the player's user config is always `user://user.cfg` in a folder chosen by `--user-dir` (default `%APPDATA%\Stokbrot\<project>`).
Why: probing this Windows showed `a.` opens `a` and `nul` opens the NUL device (asking `fs::exists` about it crashed the process), so name checks must be strict; replacing `--user-config` by a user folder keeps all settings and saves behind one scheme.
Consequence: tests must pass their own `--user-dir` (the smoke test does) or they would read a developer's real settings; `Project::resolve()` stays only for the project loader and is not the way to reach project files; a missing optional file is a `vfs.misses` count, not a failure.
