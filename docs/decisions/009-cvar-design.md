# 009 — CVars: per-layer values, instance registry, plain-text config

Decision: each cvar keeps one optional value per layer (engine, project, user, runtime) plus its code default; the effective value is the highest layer present. Registries are instances (`CVarRegistry::global()` for the engine, local ones in tests); config files are `name = value` text.
Why: per-layer storage makes "reload a file", "which layer set this" and "save only what the user changed" exact instead of guessed; the text format is what the future console accepts and is easy to hand-edit and diff.
Consequence: a config line for an unknown cvar is a warning, not stored for later (modules must register before their config loads); `CVar<T>::get()` is lock-free for numbers but locks for strings; adding a cvar type means touching `CVarValue`.
