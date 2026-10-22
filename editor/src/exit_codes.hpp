#pragma once

// Deterministic process exit codes of the editor; the same values as the player's (docs/ARCHITECTURE.md).
namespace stok::editor {

enum ExitCode : int {
    EXIT_OK = 0,              // run finished normally
    EXIT_RUNTIME_FAILURE = 1, // unexpected failure while running (device, renderer, a file that cannot be written)
    EXIT_USAGE = 2,           // bad command line
    EXIT_INPUT_FILE = 3,      // an input file (project, template) is missing or invalid
};

} // namespace stok::editor
