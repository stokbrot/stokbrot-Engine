# Phase 11 prompt (paste after /clear)

Read CLAUDE.md, docs/TASKS.md (Phase 11 and the Phase 10 reports), docs/ARCHITECTURE.md and docs/decisions/078-090. Phase 10 is done and all human checks passed; branch phase-5-lighting.

Plan Phase 11 (advanced visuals) first as 11.0-11.x in docs/TASKS.md, then build it task by task without asking between tasks: commit after each, next decision note is 091. Order: motion vectors + jitter, TAA, FSR upscaling, clustered lights, decals, GPU particles, GTAO, reflection probes + SSR, baked GI, volumetric fog.

Every task has: a toggle cvar, a debug view, a GPU timing pass in stats, a quality-preset hook, a golden image, and a before/after frame time with tools/perf_run.py (release, 1080p, level benchmark vs tests/perf/baseline_3060ti). Frame time must stay near 1-2 ms. Default off if a feature costs more than it shows. Keep the old path behind the cvar.

Rules as always: one task at a time, run every acceptance command and paste the output, zero Vulkan validation errors, run check_deps, Tracy zone + log category + stats entry, headless only (the user games on this PC; windowed checks only at the end), quote paths, edit docs with Edit or python encoding="utf-8" (never PowerShell Set-Content). Known failing tests (not mine): golden_models, scene_player, scene_roundtrip, hot_reload (dev), golden_normal_tangent (release). Leave projects/sandbox/scenes/main.scene and stray root files alone.

At the end: report in the CLAUDE.md format, add a visual-quality gate to docs/HUMAN_CHECKS.md (the user judges looks; tuning by numbers alone is poor).
