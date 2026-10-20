# 002 — Engine naming: stok

Decision: namespace `stok::`, public headers in `engine/include/stok/`, targets `stok_*`, macro `STOK_API`.
Why: the NAME table in docs/agent_task_pack.md; it replaces the roadmap's `myengine` placeholder and the old `vge` namespace.
The repository folder is not renamed to `stokvk/` (that is outside the repo's control).
