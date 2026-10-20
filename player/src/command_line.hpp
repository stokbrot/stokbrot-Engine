#pragma once

#include "stok/core/log.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace stok::player {

struct CommandLine {
    bool help = false;
    bool headless = false;
    std::optional<int64_t> frames; // run exactly this many frames; unset = until Ctrl+C
    uint64_t seed = 0;
    std::optional<std::filesystem::path> screenshot;
    std::optional<std::filesystem::path> stats;
    std::optional<std::filesystem::path> inputScript;
    std::optional<std::filesystem::path> project; // a .stokproj file or a folder containing one
    std::optional<std::filesystem::path> logFile;
    std::optional<stok::LogLevel> logLevel; // applies to every log category
};

struct ParseResult {
    CommandLine options;
    std::string error; // empty on success
};

ParseResult parseCommandLine(int argc, const char *const *argv);

const char *usageText();

} // namespace stok::player
