# 011 — Main loop: integer fixed-step clock, window state from events, headless = dummy driver

Decision: the fixed-step accumulator is integer nanoseconds x ticks-per-second (exact), window state is driven by SDL events (not by polling flags), one static `Window::pollEvents()` pumps all windows, and `--headless` means SDL's `dummy` video driver, so the same code path runs everywhere.
Why: a floating-point accumulator drifts and "exactly 60 Hz" must hold for tests and later networking; probing showed the dummy driver silently ignores minimize requests, and two windows draining SDL's one event queue would steal each other's events.
Consequence: a fixed-dt run's tick count depends on the frame time rounded to whole nanoseconds (16,666,666 ns gives 599 ticks in 600 frames, 16,666,667 gives 600); tests and the player always run headless; a per-frame sleep (`app.frame_sleep_ms`, 1 ms) replaces vsync until Phase 2 and should then be removed.
