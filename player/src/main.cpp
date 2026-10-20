#include "command_line.hpp"
#include "exit_codes.hpp"

#include "stok/core/crash.hpp"
#include "stok/core/frame_stats.hpp"
#include "stok/core/input_script.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/project.hpp"
#include "stok/core/version.hpp"

#include <chrono>
#include <csignal>
#include <cstdio>
#include <string>

STOK_DEFINE_LOG_CATEGORY(Player, "player")

namespace {

volatile std::sig_atomic_t g_interrupted = 0;

void onInterrupt(int) { g_interrupted = 1; }

} // namespace

int main(int argc, char **argv) {
    using namespace stok::player;

    const ParseResult parsed = parseCommandLine(argc, argv);
    if (!parsed.error.empty()) {
        std::fprintf(stderr, "stok_player: %s\ntry: stok_player --help\n", parsed.error.c_str());
        return EXIT_USAGE;
    }
    const CommandLine &options = parsed.options;
    if (options.help) {
        std::fputs(usageText(), stdout);
        return EXIT_OK;
    }

    stok::installCrashHandler();
    if (options.logLevel) {
        stok::logSetCategoryLevel("*", *options.logLevel, nullptr);
    }
    if (options.logFile) {
        std::string error;
        if (!stok::logAddFileSink(*options.logFile, &error)) {
            STOK_LOG_ERROR(Player, "{}", error);
            return EXIT_RUNTIME_FAILURE;
        }
    }

    std::printf("stok_player: Stokbrot Engine %s\n", stok::engineVersion());

    stok::FrameStats stats;
    stats.setRunValue("headless", options.headless);
    stats.setRunValue("seed", static_cast<int64_t>(options.seed));
    stats.setRunValue("tracy", stok::PROFILER_ENABLED);
    if (options.frames) {
        stats.setRunValue("framesRequested", *options.frames);
    }

    // every exit after argument parsing leaves a stats file behind, with the exit code in it
    auto finish = [&](int exitCode) {
        stats.setRunValue("exitCode", static_cast<int64_t>(exitCode));
        const stok::LogCounts logged = stok::logCounts();
        stats.setCounter("log.warnings", logged.warnings);
        stats.setCounter("log.errors", logged.errors);
        stats.setCounter("log.critical", logged.critical);
        stok::logFlush();
        if (options.stats) {
            std::string error;
            if (!stats.writeJson(*options.stats, &error)) {
                STOK_LOG_ERROR(Player, "cannot write stats: {}", error);
                return exitCode == EXIT_OK ? static_cast<int>(EXIT_RUNTIME_FAILURE) : exitCode;
            }
        }
        return exitCode;
    };

    if (options.project) {
        const stok::ProjectLoadResult loaded = stok::Project::load(*options.project);
        if (!loaded.project) {
            STOK_LOG_ERROR(Player, "cannot open project: {}", loaded.error);
            return finish(EXIT_INPUT_FILE);
        }
        const stok::Project &project = *loaded.project;
        std::printf("stok_player: project: %s (engine %s, start scene %s)\n", project.name().c_str(),
                    project.engineVersion().c_str(), project.startScene().c_str());
        stats.setRunValue("project", project.name());
    }

    if (options.inputScript) {
        std::string error;
        const auto script = stok::InputScript::load(*options.inputScript, &error);
        if (!script) {
            STOK_LOG_ERROR(Player, "{}", error);
            return finish(EXIT_INPUT_FILE);
        }
        stats.setCounter("inputEvents", static_cast<int64_t>(script->eventCount()));
    }

    if (options.screenshot) {
        STOK_LOG_ERROR(Player, "--screenshot is not available until Task 2.4 (no renderer yet)");
        return finish(EXIT_NOT_AVAILABLE);
    }

    std::signal(SIGINT, onInterrupt);

    // empty main loop: there is no window, input or renderer yet (Tasks 1.7, 1.8, 2.x)
    using Clock = std::chrono::steady_clock;
    for (int64_t frame = 0; (!options.frames || frame < *options.frames) && !g_interrupted; ++frame) {
        const auto start = Clock::now();
        {
            STOK_PROFILE_ZONE("frame");
            // (frame work goes here)
        }
        STOK_PROFILE_FRAME();
        const std::chrono::duration<double, std::milli> elapsed = Clock::now() - start;
        stats.addFrame(elapsed.count());
    }

    std::printf("stok_player: ran %lld frame(s)\n", static_cast<long long>(stats.frameCount()));
    return finish(EXIT_OK);
}
