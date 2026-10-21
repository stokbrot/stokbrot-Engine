#include "command_line.hpp"
#include "exit_codes.hpp"

#include "stok/core/crash.hpp"
#include "stok/core/cvar.hpp"
#include "stok/core/frame_clock.hpp"
#include "stok/core/frame_stats.hpp"
#include "stok/core/image.hpp"
#include "stok/core/jobs.hpp"
#include "stok/core/log.hpp"
#include "stok/core/memory.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/project.hpp"
#include "stok/core/version.hpp"
#include "stok/core/vfs.hpp"
#include "stok/gpu/gpu_device.hpp"
#include "stok/platform/input.hpp"
#include "stok/platform/input_script.hpp"
#include "stok/platform/input_trace.hpp"
#include "stok/platform/window.hpp"
#include "stok/render/renderer.hpp"
#include "stok/render/test_scene.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <variant>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

STOK_DEFINE_LOG_CATEGORY(Player, "player")

namespace {

namespace fs = std::filesystem;

volatile std::sig_atomic_t g_interrupted = 0;

void onInterrupt(int) { g_interrupted = 1; }

// Folder of the running executable; engine_assets/ is copied next to it by the build.
fs::path executableDirectory(const char *argv0) {
#if defined(_WIN32)
    wchar_t buffer[MAX_PATH * 4];
    const DWORD length = GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
    if (length > 0 && length < std::size(buffer)) {
        return fs::path(std::wstring(buffer, length)).parent_path();
    }
#endif
    return fs::absolute(argv0).parent_path();
}

// %APPDATA%/Stokbrot/<name>: where settings and saves of this project live by default.
fs::path defaultUserDirectory(const std::string &name) {
    fs::path base = fs::temp_directory_path();
#if defined(_WIN32)
    char *appData = nullptr;
    size_t length = 0;
    if (_dupenv_s(&appData, &length, "APPDATA") == 0 && appData != nullptr) {
        base = appData;
    }
    std::free(appData);
#endif
    std::string folder = name;
    for (char &c : folder) { // a project name is free text, a folder name is not
        if (std::string_view("<>:\"/\\|?*").find(c) != std::string_view::npos || static_cast<unsigned char>(c) < 0x20) {
            c = '_';
        }
    }
    while (!folder.empty() && (folder.back() == '.' || folder.back() == ' ')) {
        folder.pop_back();
    }
    return base / "Stokbrot" / (folder.empty() ? "player" : folder);
}

stok::FrameStats::RunValue toRunValue(const stok::CVarValue &value) {
    return std::visit([](const auto &v) -> stok::FrameStats::RunValue { return v; }, value);
}

bool isVirtualPath(const fs::path &path) { return path.string().find("://") != std::string::npos; }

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
    // A real log path can be opened right away; a virtual one (user://...) waits for the mounts.
    if (options.logFile && !isVirtualPath(*options.logFile)) {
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
    stok::Vfs vfs;
    std::optional<stok::FrameArena> frameArena; // created once the cvars are loaded; reset every frame
    std::optional<stok::JobSystem> jobs;        // ditto: its thread count is a cvar
    std::unique_ptr<stok::GpuDevice> gpu;       // only with --headless-vulkan or --screenshot until the swapchain exists (Task 2.5)
    stok::RenderView renderView;
    std::vector<stok::MeshDraw> testMeshes; // the test cube (render.test_cube)
    std::optional<stok::TestScene> testScene; // a named test scene (render.test_scene)
    std::unique_ptr<stok::Renderer> renderer;   // lives exactly as long as the GPU device does; destroyed first
    const bool presenting = !options.headless; // a real window gets a swapchain; headless runs only render offscreen
    const bool useGpu = presenting || options.headlessVulkan || options.screenshot.has_value();

    // A command-line path is either a real path or a virtual one (user://...).
    auto realPath = [&](const fs::path &argument, bool forWrite, std::string *error) -> std::optional<fs::path> {
        if (!isVirtualPath(argument)) {
            return argument;
        }
        return vfs.resolveToDisk(argument.string(), forWrite, error);
    };

    // every exit after argument parsing leaves a stats file behind, with the exit code in it
    auto finish = [&](int exitCode) {
        stats.setRunValue("exitCode", static_cast<int64_t>(exitCode));
        if (useGpu) {
            if (renderer) {
                renderer->reportStats(stats);
            }
            if (gpu) {
                gpu->reportStats(stats); // before the device goes: the memory the run still held
                renderer.reset();
                gpu.reset(); // destroy first: leak reports from vkDestroyDevice must be counted too
            }
            stats.setCounter("gpu.leaks", stok::gpuLeakedResources());
            const stok::GpuValidationCounts validation = stok::gpuValidationCounts();
            stats.setCounter("gpu.validation.errors", validation.errors);
            stats.setCounter("gpu.validation.warnings", validation.warnings);
        }
        for (const stok::CVarInfo &cvar : cvars.list()) { // cvars that differ from their default
            if (!(cvar.value == cvar.defaultValue)) {
                stats.setRunValue("cvar." + cvar.name, toRunValue(cvar.value));
            }
        }
        const stok::LogCounts logged = stok::logCounts();
        stats.setCounter("log.warnings", logged.warnings);
        stats.setCounter("log.errors", logged.errors);
        stats.setCounter("log.critical", logged.critical);
        const stok::VfsStats files = vfs.stats();
        stats.setCounter("vfs.reads", files.reads);
        stats.setCounter("vfs.writes", files.writes);
        stats.setCounter("vfs.bytesRead", files.bytesRead);
        stats.setCounter("vfs.bytesWritten", files.bytesWritten);
        stats.setCounter("vfs.misses", files.misses);
        stats.setCounter("vfs.failures", files.failures);
        for (int i = 0; i < stok::MEMORY_TAG_COUNT; ++i) { // memory per system; tags nobody used are left out
            const auto tag = static_cast<stok::MemoryTag>(i);
            const stok::MemoryTagStats memory = stok::memoryStats(tag);
            if (memory.allocations > 0) {
                const std::string prefix = std::string("memory.") + stok::memoryTagName(tag);
                stats.setCounter(prefix + ".currentBytes", memory.currentBytes);
                stats.setCounter(prefix + ".peakBytes", memory.peakBytes);
                stats.setCounter(prefix + ".allocations", memory.allocations);
            }
        }
        if (frameArena) {
            stats.setCounter("frameArena.capacityBytes", static_cast<int64_t>(frameArena->capacity()));
            stats.setCounter("frameArena.peakBytes", static_cast<int64_t>(frameArena->peak()));
        }
        if (jobs) {
            const stok::JobStats work = jobs->stats();
            stats.setCounter("jobs.threads", work.threadCount);
            stats.setCounter("jobs.parallelForCalls", work.parallelForCalls);
            stats.setCounter("jobs.jobsRun", work.jobsRun);
            stats.setCounter("jobs.batches", work.batches);
        }
        stok::logFlush();
        // Flush stdout ourselves: with the Tracy client loaded, text still buffered at process exit
        // was occasionally lost (decision 008).
        std::fflush(stdout);
        if (options.stats) {
            std::string error;
            const std::optional<fs::path> statsPath = realPath(*options.stats, true, &error);
            if (!statsPath || !stats.writeJson(*statsPath, &error)) {
                STOK_LOG_ERROR(Player, "cannot write stats: {}", error);
                return exitCode == EXIT_OK ? static_cast<int>(EXIT_RUNTIME_FAILURE) : exitCode;
            }
        }
        return exitCode;
    };

    // Runtime layer first: it beats every config file whenever those are loaded, and a bad
    // --set should fail before any work is done.
    stok::registerCoreCVars(cvars);
    stok::registerGpuCVars(cvars);
    stok::registerRenderCVars(cvars);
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

    std::optional<stok::Project> project;
    if (options.project) {
        stok::ProjectLoadResult loaded = stok::Project::load(*options.project);
        if (!loaded.project) {
            STOK_LOG_ERROR(Player, "cannot open project: {}", loaded.error);
            return finish(EXIT_INPUT_FILE);
        }
        project = std::move(loaded.project);
        std::printf("stok_player: project: %s (engine %s, start scene %s)\n", project->name().c_str(),
                    project->engineVersion().c_str(), project->startScene().c_str());
        stats.setRunValue("project", project->name());
    }

    // Mount the four schemes. A failed mount is a warning; whatever needs it fails later with a clear message.
    {
        const fs::path userDir = options.userDir ? *options.userDir : defaultUserDirectory(project ? project->name() : "player");
        const fs::path cacheDir = project ? project->rootDirectory() / ".cache" : userDir / "cache";
        std::string error;
        auto mount = [&](std::string_view scheme, const fs::path &folder, bool writable) {
            if (!vfs.mountFolder(scheme, folder, 0, writable, &error)) {
                STOK_LOG_WARN(Player, "{}", error);
            }
        };
        mount("engine", executableDirectory(argv[0]) / "engine_assets", false);
        if (project) {
            mount("project", project->rootDirectory(), false);
        }
        mount("user", userDir, true);
        mount("cache", cacheDir, true);
    }
    if (options.logFile && isVirtualPath(*options.logFile)) {
        std::string error;
        const std::optional<fs::path> logPath = realPath(*options.logFile, true, &error);
        if (!logPath || !stok::logAddFileSink(*logPath, &error)) {
            STOK_LOG_ERROR(Player, "cannot open the log file: {}", error);
            return finish(EXIT_RUNTIME_FAILURE);
        }
    }

    // config layers: engine defaults -> project -> user (a bad line is a warning, never fatal)
    auto loadLayer = [&](const std::string &path, stok::CVarLayer layer, bool expected) {
        std::string error;
        const std::optional<std::string> text = vfs.readText(path, &error);
        if (!text) {
            if (expected) {
                STOK_LOG_WARN(Player, "{}", error);
            } else {
                STOK_LOG_DEBUG(Player, "no {} config: {}", stok::cvarLayerName(layer), error);
            }
            return;
        }
        const stok::CVarLoadResult result = cvars.loadText(*text, path, layer);
        for (const std::string &problem : result.errors) {
            STOK_LOG_WARN(Player, "{}", problem);
        }
        STOK_LOG_INFO(Player, "{}: {} value(s) set", path, result.applied);
    };
    loadLayer("engine://config/engine.cfg", stok::CVarLayer::Engine, true);
    if (project) {
        // the project file's own `fixedTickRate` setting comes first; project.cfg can still override it
        if (const auto tickRate = project->setting("fixedTickRate")) {
            std::string error;
            const auto asCVarValue = std::visit([](const auto &v) { return stok::CVarValue(v); }, *tickRate);
            if (!cvars.setValue("sim.tick_rate", asCVarValue, stok::CVarLayer::Project, &error)) {
                STOK_LOG_WARN(Player, "project setting fixedTickRate: {}", error);
            }
        }
        loadLayer("project://config/project.cfg", stok::CVarLayer::Project, false);
    }
    loadLayer("user://user.cfg", stok::CVarLayer::User, false);

    // the cvar is validated (1 KiB .. 1 GiB), so this cannot fail
    frameArena.emplace(static_cast<size_t>(std::get<int64_t>(cvars.info("mem.frame_arena_kib")->value)) * 1024,
                       stok::MemoryTag::Temp);

    // jobs.threads is validated (0..256); 0 means all hardware threads
    jobs.emplace(static_cast<uint32_t>(std::get<int64_t>(cvars.info("jobs.threads")->value)));
    stok::bindJobSystemToCVars(*jobs, cvars);

    std::optional<stok::InputScript> script;
    if (options.inputScript) {
        std::string error;
        const std::optional<fs::path> scriptPath = realPath(*options.inputScript, false, &error);
        script = scriptPath ? stok::InputScript::load(*scriptPath, &error) : std::nullopt;
        if (!script) {
            STOK_LOG_ERROR(Player, "{}", error);
            return finish(EXIT_INPUT_FILE);
        }
        stats.setCounter("inputEvents", static_cast<int64_t>(script->eventCount()));
    }

    // the input state, with its gamepad dead zones following the cvars (also while the game runs)
    stok::InputState input;
    {
        auto applyDeadzones = [&] {
            input.setGamepadDeadzones(static_cast<float>(std::get<double>(cvars.info("input.gamepad_deadzone")->value)),
                                      static_cast<float>(std::get<double>(cvars.info("input.trigger_deadzone")->value)));
        };
        applyDeadzones();
        cvars.onChange("input.gamepad_deadzone", [applyDeadzones](const stok::CVarValue &) { applyDeadzones(); });
        cvars.onChange("input.trigger_deadzone", [applyDeadzones](const stok::CVarValue &) { applyDeadzones(); });
    }
    std::optional<stok::InputTrace> inputTrace;
    if (options.inputTrace) {
        inputTrace.emplace();
    }

    // --- window and main loop ----------------------------------------------------------------
    auto intCVar = [&](const char *name) { return std::get<int64_t>(cvars.info(name)->value); }; // validated ranges
    std::unique_ptr<stok::Window> window;
    {
        std::string error;
        window = stok::Window::create({.title = project ? "Stokbrot Engine - " + project->name() : "Stokbrot Engine",
                                       .width = 1280,
                                       .height = 720,
                                       .resizable = true,
                                       .headless = options.headless,
                                       .vulkan = presenting},
                                      &error);
        if (!window) {
            STOK_LOG_ERROR(Player, "{}", error);
            return finish(EXIT_RUNTIME_FAILURE);
        }
        stats.setRunValue("videoDriver", window->videoDriver());
    }
    if (options.relativeMouse) {
        const bool on = window->setRelativeMouseMode(true);
        stats.setRunValue("relativeMouse", on);
        STOK_LOG_INFO(Player, "relative mouse mode {}", on ? "on: the pointer is captured, motion is raw" : "refused by the video driver");
    }

    if (useGpu) {
        std::string error;
        gpu = stok::GpuDevice::create(
            {.appName = project ? project->name() : "Stokbrot Player",
             .validation = std::get<bool>(cvars.info("gpu.validation")->value),
             .window = presenting ? window.get() : nullptr,
             .simulateMissingFeature = std::get<std::string>(cvars.info("gpu.simulate_missing_feature")->value)},
            &error);
        if (!gpu) {
            STOK_LOG_ERROR(Player, "cannot create the GPU device: {}", error);
            return finish(EXIT_RUNTIME_FAILURE);
        }
        const stok::GpuDeviceInfo &device = gpu->info();
        stats.setRunValue("gpu.device", device.name);
        stats.setRunValue("gpu.type", device.type);
        stats.setRunValue("gpu.apiVersion", device.apiVersion);
        stats.setRunValue("gpu.driver", device.driver);
        stats.setRunValue("gpu.validation", device.validation);

        renderer = stok::Renderer::create(*gpu,
                                          {.width = static_cast<uint32_t>(std::get<int64_t>(cvars.info("render.width")->value)),
                                           .height = static_cast<uint32_t>(std::get<int64_t>(cvars.info("render.height")->value)),
                                           .vfs = &vfs,
                                           .ui = std::get<bool>(cvars.info("render.ui")->value)},
                                          &error);
        if (!renderer) {
            STOK_LOG_ERROR(Player, "cannot create the renderer: {}", error);
            return finish(EXIT_RUNTIME_FAILURE);
        }
        // validated by the cvar, so this cannot fail
        stok::parseClearColor(std::get<std::string>(cvars.info("render.clear_color")->value), renderView.clearColor, nullptr);
        renderView.drawTestTriangle = std::get<bool>(cvars.info("render.test_triangle")->value);
        if (std::get<bool>(cvars.info("render.ui_test_window")->value)) {
            renderView.ui = [] { stok::drawUiTestWindow(); };
        }
        if (std::get<bool>(cvars.info("render.test_cube")->value)) {
            const stok::MeshHandle cube = renderer->createMesh(stok::makeColorCube(), "test_cube", &error);
            if (cube.isNull()) {
                STOK_LOG_ERROR(Player, "cannot create the test cube: {}", error);
                return finish(EXIT_RUNTIME_FAILURE);
            }
            testMeshes.push_back({.mesh = cube});
        }
        if (const std::string sceneName = std::get<std::string>(cvars.info("render.test_scene")->value); !sceneName.empty()) {
            testScene.emplace();
            if (!stok::buildTestScene(*renderer, sceneName, &*testScene, &error)) {
                STOK_LOG_ERROR(Player, "cannot build the test scene: {}", error);
                return finish(EXIT_RUNTIME_FAILURE);
            }
        }
    }
    if (gpu && gpu->hasSwapchain()) { // the present mode follows its cvar, also while the game runs
        auto applyPresentMode = [&] {
            stok::GpuPresentMode mode = stok::GpuPresentMode::Fifo;
            stok::gpuPresentModeFromName(std::get<std::string>(cvars.info("gpu.present_mode")->value), &mode); // validated
            gpu->setPresentMode(mode);
        };
        applyPresentMode();
        cvars.onChange("gpu.present_mode", [applyPresentMode](const stok::CVarValue &) { applyPresentMode(); });
    }

    stok::FrameClock clock({.tickRate = static_cast<int>(intCVar("sim.tick_rate")),
                            .maxFrameNanoseconds = intCVar("sim.max_frame_time_ms") * 1'000'000});
    const int64_t fixedDtNanoseconds = options.fixedDt ? std::llround(*options.fixedDt * 1e9) : 0;
    if (options.fixedDt) {
        stats.setRunValue("fixedDtNanoseconds", fixedDtNanoseconds);
    }

    std::signal(SIGINT, onInterrupt);

    using Clock = std::chrono::steady_clock;
    int64_t renderedFrames = 0; // frames that simulated and drew; --frames counts these
    int64_t skippedFrames = 0;  // loop iterations spent asleep because the window was minimized or unfocused
    auto lastFrameTime = Clock::now();
    const auto loopStart = lastFrameTime;
    while (!g_interrupted && (!options.frames || renderedFrames < *options.frames)) {
        // A scripted run ignores the real devices (the script is the only input), a normal run feeds them in.
        stok::Window::pollEvents(script ? nullptr : &input);
        const stok::WindowState &windowState = window->state();
        if (windowState.closeRequested) {
            STOK_LOG_INFO(Player, "the window was closed");
            break;
        }
        // Minimized or unfocused: sleep instead of rendering (laptops and handhelds will thank us).
        // A headless window has no real focus, so only a minimize event counts there.
        if (windowState.minimized || (!options.headless && !windowState.focused)) {
            ++skippedFrames;
            std::this_thread::sleep_for(std::chrono::milliseconds(intCVar("app.background_sleep_ms")));
            lastFrameTime = Clock::now(); // the time spent asleep is not game time
            continue;
        }

        const auto frameStart = Clock::now();
        const int64_t deltaNanoseconds =
            fixedDtNanoseconds > 0 ? fixedDtNanoseconds
                                   : std::chrono::duration_cast<std::chrono::nanoseconds>(frameStart - lastFrameTime).count();
        lastFrameTime = frameStart;

        frameArena->reset(); // everything allocated from the arena last frame is gone now
        if (script) { // the scripted events of this frame happen before its ticks, in file order
            for (const stok::ScriptedEvent &scripted : script->eventsFor(renderedFrames)) {
                input.apply(scripted.event);
            }
        }
        const stok::FrameStep step = clock.advance(deltaNanoseconds);
        {
            STOK_PROFILE_ZONE("frame");
            for (int tick = 0; tick < step.ticks; ++tick) {
                STOK_PROFILE_ZONE("tick");
                // Only the first tick after an edge sees it (later ticks of the frame see none), and an edge
                // that happens in a frame without a tick waits for the next frame's first tick.
                const stok::TickInput edges = input.consumeForTick();
                if (inputTrace) {
                    inputTrace->recordTick(edges);
                }
                // fixed-step simulation goes here: physics, gameplay, scripts (Phases 4 and 7)
            }
            {
                STOK_PROFILE_ZONE("present");
                if (renderer && !testMeshes.empty()) {
                    stok::makeTestCubeViewProjection(static_cast<float>(renderer->width()) / static_cast<float>(renderer->height()),
                                                     renderView.viewProjection);
                    renderView.meshes = testMeshes;
                }
                if (renderer && testScene) {
                    const glm::mat4 viewProjection = stok::cameraViewProjection(
                        testScene->camera, static_cast<float>(renderer->width()) / static_cast<float>(renderer->height()));
                    std::memcpy(renderView.viewProjection, &viewProjection[0][0], sizeof(renderView.viewProjection));
                    renderView.meshes = testScene->draws;
                    renderView.quads = testScene->quads;
                }
                if (renderer) { // with --screenshot every frame is copied out, so the last one is what ends up in the file
                    renderer->renderFrame(renderView, options.screenshot.has_value());
                }
                // presentation goes here, drawing with step.alpha (Phase 2): animation, camera (reads the mouse
                // motion once per frame, never inside a tick), render
            }
        }
        if (inputTrace) {
            inputTrace->recordFrame(renderedFrames, input);
        }
        input.endFrame(); // pressed/released and the mouse motion belong to this frame only
        STOK_PROFILE_FRAME();
        stats.addFrame(std::chrono::duration<double, std::milli>(Clock::now() - frameStart).count());
        ++renderedFrames;

        // A run that does not present has no vsync to wait for, so do not spin a whole core; a fixed-dt run goes as fast as it can.
        if (fixedDtNanoseconds == 0 && !presenting) { // a presenting run is paced by the present mode (vsync with fifo)
            if (const int64_t sleepMs = intCVar("app.frame_sleep_ms"); sleepMs > 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(sleepMs));
            }
        }
    }

    // For checking the timing by hand: in a real-time run the simulated time must follow the wall clock of the loop
    // (it lags by the last frame's sleep), and ticks must be exactly floor(simulated seconds x tick rate).
    const int64_t loopWallNanoseconds = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - loopStart).count();
    const stok::FrameClock::Totals &simulated = clock.totals();
    stats.setCounter("sim.wallNanoseconds", loopWallNanoseconds);
    stats.setCounter("sim.simulatedNanoseconds", simulated.simulatedNanoseconds);
    stats.setCounter("sim.frames", renderedFrames);
    stats.setCounter("sim.ticks", simulated.ticks);
    stats.setCounter("sim.clampedFrames", simulated.clampedFrames);
    stats.setCounter("sim.skippedFrames", skippedFrames);
    stats.setCounter("sim.tickRate", clock.tickRate());
    stats.setRunValue("fps", clock.framesPerSecond());
    stats.setCounter("input.eventsApplied", input.eventsApplied());
    stats.setCounter("input.gamepads", input.connectedGamepads());
    if (script) {
        const int64_t unplayed = std::count_if(script->events().begin(), script->events().end(),
                                               [&](const stok::ScriptedEvent &e) { return e.frame >= renderedFrames; });
        stats.setCounter("input.scriptEventsUnplayed", unplayed);
        if (unplayed > 0) {
            STOK_LOG_WARN(Player, "{} scripted input event(s) were never played: the run ended after {} frame(s)", unplayed,
                          renderedFrames);
        }
    }
    if (inputTrace) {
        std::string error;
        const std::optional<fs::path> tracePath = realPath(*options.inputTrace, true, &error);
        if (!tracePath || !inputTrace->writeJson(*tracePath, &error)) {
            STOK_LOG_ERROR(Player, "cannot write the input trace: {}", error);
            return finish(EXIT_RUNTIME_FAILURE);
        }
    }
    if (options.screenshot) {
        std::string error;
        stok::ImageRgba8 picture;
        const std::optional<fs::path> shotPath = realPath(*options.screenshot, true, &error);
        if (renderedFrames == 0) {
            STOK_LOG_ERROR(Player, "cannot take a screenshot: no frame was rendered");
            return finish(EXIT_RUNTIME_FAILURE);
        }
        if (!shotPath || !renderer->readLastCapture(&picture, &error) || !stok::writePng(*shotPath, picture, &error)) {
            STOK_LOG_ERROR(Player, "cannot save the screenshot: {}", error);
            return finish(EXIT_RUNTIME_FAILURE);
        }
        STOK_LOG_INFO(Player, "screenshot {}x{} saved to {}", picture.width, picture.height, shotPath->string());
    }
    std::printf("stok_player: ran %lld frame(s), %lld tick(s) at %d Hz\n", static_cast<long long>(renderedFrames),
                static_cast<long long>(simulated.ticks), clock.tickRate());

    if (options.saveConfig) {
        std::string error;
        if (!vfs.writeFile("user://user.cfg", cvars.saveText(), &error)) {
            STOK_LOG_ERROR(Player, "cannot save the user config: {}", error);
            return finish(EXIT_RUNTIME_FAILURE);
        }
        STOK_LOG_INFO(Player, "saved user://user.cfg");
    }
    return finish(EXIT_OK);
}
