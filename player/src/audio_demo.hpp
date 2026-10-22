#pragma once

#include "command_line.hpp"

namespace stok::player {

// Task 7.9: `--audio-demo SECONDS`. A looping hum orbits the listener (front, right, behind, left) on the "music" bus while footstep events
// with three variations alternate left and right on "sfx". With --audio-dump FILE the mixer renders offline into a float WAV (deterministic, no
// device); with --headless and no dump it renders offline and discards the samples; otherwise it plays on the default device in real time.
// Returns an exit code (0 ok, 1 failure).
int runAudioDemo(const CommandLine &options);

} // namespace stok::player
