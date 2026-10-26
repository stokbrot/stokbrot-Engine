#pragma once

// Deterministic process exit codes of the player. Scripts and tests rely on these values;
// keep them in sync with docs/ARCHITECTURE.md and the --help text.
namespace stok::player {

enum ExitCode : int {
    EXIT_OK = 0,              // run finished normally
    EXIT_RUNTIME_FAILURE = 1, // unexpected failure while running (e.g. stats file not writable)
    EXIT_USAGE = 2,           // bad command line
    EXIT_INPUT_FILE = 3,      // an input file (input script, project) is missing or invalid
    EXIT_NOT_AVAILABLE = 4,   // feature exists as a flag but is not implemented yet; --bake-lightmaps on a GPU without ray query (Task 11.9b)
};

} // namespace stok::player
