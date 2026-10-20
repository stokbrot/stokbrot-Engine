# 007 — Phase 1 order and the logging design

Decision: Phase 1 runs 1.1 → 1.9 (Tracy) → 1.2 … 1.8; logging is spdlog behind our own macros (`STOK_LOG_*`, `std::format` syntax, categories with levels); job system wraps enkiTS; cvar config files are `name = value`; TSan checks are deferred to CI or a human (MSVC has none).
Why: Tracy early means rule 9 (a zone per system) holds for every later task instead of being retrofitted; spdlog stays private so the backend can change without touching callers; the format string is mandatory because MSVC's default preprocessor has no `__VA_OPT__`.
Consequence: no public header may include spdlog or fmt; level names are ours (`warn`, not spdlog's `warning`); ASan runs and single-thread-equivalence tests stand in for TSan until CI exists.
Update (Task 1.6): the job system wraps enkiTS as planned. The "TSan clean" acceptance cannot be met on this machine, so it stays open for CI or a human run; the substitutes (exact-once and threaded==single-threaded checks, a real-overlap test, 60 stress repeats under ASan and release) are listed in docs/ARCHITECTURE.md. Also learned: enkiTS's batch size is only a grain-size hint.
