# 005 — Dependency check: tools/check_deps.py

Decision: a stdlib-only script enforces CLAUDE.md rules 5 and 6 on every #include; the module table (ALLOWED) lives in the script. It runs as `cmake --build build/dev --target check_deps` and as ctest tests `check_deps` and `check_deps_self_test`.
Scope: engine/include and engine/src (module direction, public never includes private); editor, player, cooker, projects, tests (only `stok/...` headers, never engine/src). samples/ is exempt (decision 003). Unresolvable quoted includes are treated as third-party and ignored.
Adding a module (e.g. platform, gpu): create its folder; an unknown module directory is itself an error until it is added to ALLOWED.
