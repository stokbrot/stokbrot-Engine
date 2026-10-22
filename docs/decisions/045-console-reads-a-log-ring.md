# 045 The Console reads a ring in the log module

- `logWrite` also appends to a 4000-line ring (`logHistory(afterSerial, out)`); the editor polls it, no sink or callback is registered, so nothing can run on a logging thread.
- Project settings are saved by `Project::save`, which patches `startScene` and `settings` into the existing JSON instead of re-serializing the whole project.
- Rejected: a spdlog sink in the editor (needs a thread-safe queue and a lifetime story for the panel).
