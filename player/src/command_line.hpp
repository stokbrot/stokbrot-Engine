#pragma once

#include "stok/core/log.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace stok::player {

struct CommandLine {
    bool help = false;
    bool headless = false;
    bool headlessVulkan = false; // --headless-vulkan: headless, and create the Vulkan device (Task 2.1)
    bool relativeMouse = false; // capture the pointer and read raw motion (for checking mouse input by hand)
    std::optional<int64_t> frames; // run exactly this many frames; unset = until Ctrl+C
    uint64_t seed = 0;
    std::optional<double> fixedDt; // seconds per frame instead of the real clock: deterministic, no sleeping
    std::optional<std::filesystem::path> screenshot;
    std::optional<std::filesystem::path> stats;
    std::optional<std::filesystem::path> inputScript;
    std::optional<std::filesystem::path> inputTrace; // per-frame input state as JSON (for tests and debugging)
    std::optional<std::filesystem::path> project; // a .stokproj file or a folder containing one
    std::optional<std::filesystem::path> saveScene; // write the world to this .scene file when the run ends successfully
    std::optional<std::filesystem::path> scene;   // a .scene file to load (default: the project's startScene, if it exists)
    std::optional<std::filesystem::path> logFile;
    std::optional<stok::LogLevel> logLevel; // applies to every log category
    std::vector<std::string> set;           // "name=value" strings from --set, in order
    std::optional<std::filesystem::path> userDir; // the real folder behind user:// (default: %APPDATA%/Stokbrot/<name>)
    std::string crashTest;                          // --crash-test access|abort|exception (Task 12.3): crashes after the mounts, for tests
    std::optional<double> audioDemo;                // --audio-demo SECONDS (Task 7.9): an audio-only run, no window or GPU
    std::optional<std::filesystem::path> audioDump; // --audio-dump FILE: render the demo offline into a float WAV
    std::optional<std::string> benchmark;           // --benchmark NAME (Task 10.0): engine_assets/bench/NAME.json sets scene, frames, cvars
    std::optional<std::filesystem::path> benchOut;  // --bench-out PATH: the result file (default bench_NAME.json)
    bool bakeLightmaps = false;             // --bake-lightmaps (Task 11.9b): bake the scene's lightmaps headless, then exit
    bool forceNoRayQuery = false;           // --force-no-ray-query: pretend the GPU has no ray query (tests of the refusal)
    std::optional<std::filesystem::path> dumpReference; // --dump-reference PATH (Task 13.10): every cvar and component as JSON, for the manual
    bool saveConfig = false;                // write user://user.cfg at the end of a successful run
};

struct ParseResult {
    CommandLine options;
    std::string error; // empty on success
};

ParseResult parseCommandLine(int argc, const char *const *argv);

const char *usageText();

} // namespace stok::player
