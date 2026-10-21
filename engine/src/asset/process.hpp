#pragma once

#include <filesystem>
#include <string>
#include <vector>

// Runs a program and waits for it (internal to the asset module; the hot reload watcher runs the cooker with it).

namespace stok {

struct ProcessResult {
    bool started = false; // false: the program could not be started (`output` says why)
    int exitCode = -1;
    std::string output;   // stdout and stderr together
};

ProcessResult runProcess(const std::filesystem::path &program, const std::vector<std::string> &arguments);

} // namespace stok
