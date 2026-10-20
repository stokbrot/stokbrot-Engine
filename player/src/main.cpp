#include "command_line.hpp"
#include "exit_codes.hpp"

#include "stok/core/crash.hpp"
#include "stok/core/cvar.hpp"
#include "stok/core/frame_stats.hpp"
#include "stok/core/input_script.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/project.hpp"
#include "stok/core/version.hpp"

#include <chrono>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <string>
#include <variant>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

STOK_DEFINE_LOG_CATEGORY(Player, "player")

namespace {

volatile std::sig_atomic_t g_interrupted = 0;

void onInterrupt(int) { g_interrupted = 1; }

// Folder of the running executable; engine_assets/ is copied next to it by the build.
std::filesystem::path executableDirectory(const char *argv0) {
#if defined(_WIN32)
    wchar_t buffer[MAX_PATH * 4];
    const DWORD length = GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
    if (length > 0 && length < std::size(buffer)) {
        return std::filesystem::path(std::wstring(buffer, length)).parent_path();
    }
#endif
    return std::filesystem::absolute(argv0).parent_path();
}

stok::FrameStats::RunValue toRunValue(const stok::CVarValue &value) {
    return std::visit([](const auto &v) -> stok::FrameStats::RunValue { return v; }, value);
}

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
        std::fflush(stdout);
        return EXIT_OK;
    }

    stok::installCrashHandler();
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

    stok::CVarRegistry &cvars = stok::CVarRegistry::global();

    // every exit after argument parsing leaves a stats file behind, with the exit code in it
    auto finish = [&](int exitCode) {
        stats.setRunValue("exitCode", static_cast<int64_t>(exitCode));
        for (const stok::CVarInfo &cvar : cvars.list()) { // cvars that differ from their default
            if (!(cvar.value == cvar.defaultValue)) {
                stats.setRunValue("cvar." + cvar.name, toRunValue(cvar.value));
            }
        }
        const stok::LogCounts logged = stok::logCounts();
        stats.setCounter("log.warnings", logged.warnings);
        stats.setCounter("log.errors", logged.errors);
        stats.setCounter("log.critical", logged.critical);
        stok::logFlush();
        // Flush stdout ourselves: with the Tracy client loaded, text still buffered at process exit
        // was occasionally lost (decision 008).
        std::fflush(stdout);
        if (options.stats) {
            std::string error;
            if (!stats.writeJson(*options.stats, &error)) {
                STOK_LOG_ERROR(Player, "cannot write stats: {}", error);
                return exitCode == EXIT_OK ? static_cast<int>(EXIT_RUNTIME_FAILURE) : exitCode;
            }
        }
        return exitCode;
    };

    // Runtime layer first: it beats every config file whenever those are loaded, and a bad
    // --set should fail before any work is done.
    stok::registerCoreCVars(cvars);
    {
        std::string error;
        if (options.logLevel &&
            !cvars.setFromString("log.level", stok::logLevelName(*options.logLevel), stok::CVarLayer::Runtime, &error)) {
            STOK_LOG_ERROR(Player, "{}", error);
            return finish(EXIT_USAGE);
        }
        for (const std::string &assignment : options.set) {
            const size_t equals = assignment.find('=');
            if (!cvars.setFromString(assignment.substr(0, equals), assignment.substr(equals + 1),
                                     stok::CVarLayer::Runtime, &error)) {
                STOK_LOG_ERROR(Player, "--set {}: {}", assignment, error);
                return finish(EXIT_USAGE);
            }
        }
    }

    std::filesystem::path projectConfig;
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
        projectConfig = project.rootDirectory() / "config" / "project.cfg";
    }

    // config layers: engine defaults -> project -> user (a bad line is a warning, never fatal)
    auto loadLayer = [&](const std::filesystem::path &path, stok::CVarLayer layer, bool expected) {
        const stok::CVarLoadResult result = cvars.loadFile(path, layer);
        for (const std::string &error : result.errors) {
            if (!result.opened && !expected) {
                STOK_LOG_DEBUG(Player, "no {} config: {}", stok::cvarLayerName(layer), error);
            } else {
                STOK_LOG_WARN(Player, "{}", error);
            }
        }
        if (result.opened) {
            STOK_LOG_INFO(Player, "{} config {}: {} value(s) set", stok::cvarLayerName(layer), path.string(), result.applied);
        }
    };
    loadLayer(executableDirectory(argv[0]) / "engine_assets" / "config" / "engine.cfg", stok::CVarLayer::Engine, true);
    if (!projectConfig.empty()) {
        loadLayer(projectConfig, stok::CVarLayer::Project, false);
    }
    if (options.userConfig) {
        loadLayer(*options.userConfig, stok::CVarLayer::User, false);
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

    if (options.saveConfig) {
        std::string error;
        if (!cvars.saveFile(*options.userConfig, &error)) {
            STOK_LOG_ERROR(Player, "cannot save the user config: {}", error);
            return finish(EXIT_RUNTIME_FAILURE);
        }
        STOK_LOG_INFO(Player, "saved user config {}", options.userConfig->string());
    }
    return finish(EXIT_OK);
}
