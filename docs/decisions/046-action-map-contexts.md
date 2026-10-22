# 046 Actions are a JSON ActionMap evaluated once per frame

- `ActionMap` (config, immutable) + `ActionState` (evaluation) live in `platform/input_actions`; they read `InputState`/`TickInput`, nothing new reaches SDL. Contexts have a priority and a `blocking` flag: an enabled blocking context hides all lower ones.
- Button edges come from the raw device edges (a tap inside one frame still gives pressed + released); axis bindings add up and are clamped unless `"clamp": false`.
- Rejected: rebinding at runtime and saving user overrides (not in 7.1's criteria), per-device action sets, key chords.
