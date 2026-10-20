# 008 — Tracy: public dependency, on-demand, off in release

Decision: the Tracy client is linked PUBLIC to `stok_engine` when `STOK_TRACY` is ON (`debug`, `dev`) and not at all when OFF (`release`); the vcpkg port is used with its `on-demand` feature, and all code uses `STOK_PROFILE_*` from `stok/core/profile.hpp`.
Why: a zone is a scoped object created in the caller's code, so the Tracy header must be visible to callers; on-demand means no memory piles up when no profiler is attached; not linking in release removes the DLL and every zone.
Consequence: the only third-party header allowed in a public header, and only inside `profile.hpp` behind `STOK_TRACY`; one zone per scope; viewing zones needs the Tracy GUI (not installed; `tracy[gui-tools]` can build it, or download a release).
