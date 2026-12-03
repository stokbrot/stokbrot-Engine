#include "audio_demo.hpp"
#include "command_line.hpp"
#include "exit_codes.hpp"
#include "fly_camera.hpp"
#include "lightmap_bake_run.hpp"
#include "stok/asset/asset_manager.hpp"
#include "stok/asset/asset_watcher.hpp"
#include "stok/asset/model_loader.hpp"
#include "stok/core/benchmark.hpp"
#include "stok/core/crash.hpp"
#include "stok/core/cvar.hpp"
#include "stok/core/frame_clock.hpp"
#include "stok/core/frame_stats.hpp"
#include "stok/core/image.hpp"
#include "stok/core/jobs.hpp"
#include "stok/core/localization.hpp"
#include "stok/core/log.hpp"
#include "stok/core/memory.hpp"
#include "stok/core/perf_recorder.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/project.hpp"
#include "stok/core/version.hpp"
#include "stok/core/vfs.hpp"
#include "stok/game/data_store.hpp"
#include "stok/game/game_module.hpp"
#include "stok/game/gameplay.hpp"
#include "stok/game/particle_library.hpp"
#include "stok/gpu/gpu_device.hpp"
#include "stok/platform/input.hpp"
#include "stok/platform/input_actions.hpp"
#include "stok/platform/input_script.hpp"
#include "stok/platform/input_trace.hpp"
#include "stok/platform/window.hpp"
#include "stok/render/camera.hpp"
#include "stok/render/lightmap_baker.hpp"
#include "stok/render/perf_overlay.hpp"
#include "stok/render/quality.hpp"
#include "stok/render/renderer.hpp"
#include "stok/render/test_scene.hpp"
#include "stok/runtime/animation_runtime.hpp"
#include "stok/runtime/audio_runtime.hpp"
#include "stok/runtime/gameplay_glue.hpp"
#include "stok/runtime/nav_runtime.hpp"
#include "stok/runtime/physics_runtime.hpp"
#include "stok/runtime/player_runtime.hpp"
#include "stok/runtime/save_game.hpp"
#include "stok/runtime/scene_lightmaps.hpp"
#include "stok/runtime/scene_runtime.hpp"
#include "stok/runtime/ui_runtime.hpp"
#include "stok/scene/components.hpp"
#include "stok/scene/reflection.hpp"
#include "stok/scene/serialization.hpp"
#include "stok/scene/transform.hpp"
#include "stok/scene/world.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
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

// Decision 121: a save stores the level as project://scenes/x.scene, not as a path of this machine.
std::string levelName(const fs::path &root, const fs::path &scene) {
    if (scene.generic_string().find("://") != std::string::npos) {
        return scene.generic_string();
    }
    if (!root.empty()) {
        std::error_code ec;
        const fs::path relative = fs::relative(scene, root, ec);
        const std::string text = relative.generic_string();
        if (!ec && !text.empty() && text.rfind("..", 0) != 0 && !relative.is_absolute()) {
            return "project://" + text;
        }
    }
    return scene.generic_string();
}

volatile std::sig_atomic_t g_interrupted = 0;

void onInterrupt(int) {
    g_interrupted = 1;
}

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
        if (std::string_view("<>:\"/\\|?*").find(c) != std::string_view::npos ||
            static_cast<unsigned char>(c) < 0x20) {
            c = '_';
        }
    }
    while (!folder.empty() && (folder.back() == '.' || folder.back() == ' ')) {
        folder.pop_back();
    }
    return base / "Stokbrot" / (folder.empty() ? "player" : folder);
}

// a cvar's value as the text setFromString() reads back
std::string cvarText(const stok::CVarValue &value) {
    if (const bool *b = std::get_if<bool>(&value)) {
        return *b ? "true" : "false";
    }
    if (const int64_t *i = std::get_if<int64_t>(&value)) {
        return std::to_string(*i);
    }
    if (const double *d = std::get_if<double>(&value)) {
        return std::format("{}", *d);
    }
    return std::get<std::string>(value);
}

stok::FrameStats::RunValue toRunValue(const stok::CVarValue &value) {
    return std::visit([](const auto &v) -> stok::FrameStats::RunValue { return v; }, value);
}

bool isVirtualPath(const fs::path &path) {
    return path.string().find("://") != std::string::npos;
}

std::string jsonText(std::string_view text) {
    std::string out = "\"";
    for (const char c : text) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (c == '\n') {
            out += "\\n";
        } else if (static_cast<unsigned char>(c) < 0x20) {
            out += ' ';
        } else {
            out += c;
        }
    }
    return out + "\"";
}

// Task 13.10: the registries as JSON for the manual (tools/make_manual.py).
bool writeReference(const std::filesystem::path &path, const stok::CVarRegistry &cvars) {
    std::string out = "{\"cvars\":[";
    bool first = true;
    for (const stok::CVarInfo &info : cvars.list()) {
        std::string value;
        if (const auto *b = std::get_if<bool>(&info.defaultValue)) {
            value = *b ? "true" : "false";
        } else if (const auto *i = std::get_if<int64_t>(&info.defaultValue)) {
            value = std::to_string(*i);
        } else if (const auto *d = std::get_if<double>(&info.defaultValue)) {
            value = std::format("{}", *d);
        } else {
            value = std::get<std::string>(info.defaultValue);
        }
        out += std::string(first ? "" : ",") + "{\"name\":" + jsonText(info.name) + ",\"type\":" + jsonText(stok::cvarTypeName(info.type)) +
               ",\"default\":" + jsonText(value) + ",\"saved\":" + (info.flags & stok::CVAR_SAVED ? "true" : "false") +
               ",\"readOnly\":" + (info.flags & stok::CVAR_READ_ONLY ? "true" : "false") + ",\"description\":" + jsonText(info.description) + "}";
        first = false;
    }
    out += "],\"components\":[";
    stok::TypeRegistry types;
    stok::registerBuiltinComponents(types);
    first = true;
    for (const stok::ComponentInfo *component : types.components()) {
        out += std::string(first ? "" : ",") + "{\"name\":" + jsonText(component->name) + ",\"tag\":" + (component->isTag ? "true" : "false") + ",\"fields\":[";
        first = false;
        bool firstField = true;
        for (const stok::FieldInfo &field : component->fields) {
            out += std::string(firstField ? "" : ",") + "{\"name\":" + jsonText(field.name) + ",\"type\":" + jsonText(stok::fieldTypeName(field.type)) +
                   ",\"tooltip\":" + jsonText(field.tooltip) + "}";
            firstField = false;
        }
        out += "]}";
    }
    out += "]}\n";
    std::ofstream file(path, std::ios::binary);
    file << out;
    return static_cast<bool>(file);
}

} // namespace

int main(int argc, char **argv) {
    using namespace stok::player;

    const ParseResult parsed = parseCommandLine(argc, argv);
    if (!parsed.error.empty()) {
        std::fprintf(stderr, "stok_player: %s\ntry: stok_player --help\n", parsed.error.c_str());
        return EXIT_USAGE;
    }
    CommandLine options = parsed.options;
    if (options.help) {
        std::fputs(usageText(), stdout);
        std::fflush(stdout);
        return EXIT_OK;
    }
    // Task 10.0: a benchmark is a preset of frames, fixed dt, scene, input script and cvars (its
    // cvars come first, so --set wins)
    std::optional<stok::BenchmarkSpec> benchmark;
    if (options.benchmark) {
        stok::BenchmarkSpec spec;
        std::string benchError;
        if (!stok::loadBenchmark(executableDirectory(argv[0]) / "engine_assets" / "bench" /
                                     (*options.benchmark + ".json"),
                                 &spec, &benchError)) {
            std::fprintf(stderr, "stok_player: --benchmark: %s\n", benchError.c_str());
            return EXIT_USAGE;
        }
        if (options.headless) { // a benchmark needs the GPU
            options.headlessVulkan = true;
        }
        if (!options.frames) { // an explicit --frames wins (tests run a short one); the warmup then
                               // shrinks to half of it
            options.frames = spec.frames;
        }
        spec.warmup = std::min(spec.warmup, *options.frames / 2);
        options.fixedDt = spec.fixedDt;
        if (!spec.scene.empty() && !options.scene) {
            options.scene = fs::path(spec.scene);
        }
        if (!spec.inputScript.empty() && !options.inputScript) {
            options.inputScript = spec.inputScript;
        }
        std::vector<std::string> assignments;
        for (const auto &[name, value] : spec.cvars) {
            assignments.push_back(name + "=" + value);
        }
        options.set.insert(options.set.begin(), assignments.begin(), assignments.end());
        benchmark = std::move(spec);
    }

    stok::installCrashHandler({.directory = options.userDir ? *options.userDir / "crashes" : fs::path(),
                               .programName = "stok_player",
                               .showMessageBox = !options.headless});
    // A real log path can be opened right away; a virtual one (user://...) waits for the mounts.
    if (options.logFile && !isVirtualPath(*options.logFile)) {
        std::string error;
        if (!stok::logAddFileSink(*options.logFile, &error)) {
            STOK_LOG_ERROR(Player, "{}", error);
            return EXIT_RUNTIME_FAILURE;
        }
    }

    std::printf("stok_player: Stokbrot Engine %s\n", stok::engineVersion());

    if (options.audioDemo) { // Task 7.9: an audio-only run
        return runAudioDemo(options);
    }

    if (options.bakeLightmaps) { // Task 11.9b: the lightmap baker, headless, then exit
        return runLightmapBake(options, argv[0]);
    }

    const auto startupBegin = std::chrono::steady_clock::now(); // player.startup_ms: process start to first frame
    stok::FrameStats stats;
    stok::PerfRecorder perf; // Task 10.0: the newest frames' CPU, GPU per pass, draws and triangles
    int64_t perfDrawCalls = 0;
    int64_t perfTriangles = 0;
    stats.setRunValue("headless", options.headless);
    stats.setRunValue("seed", static_cast<int64_t>(options.seed));
    stats.setRunValue("tracy", stok::PROFILER_ENABLED);
    if (options.frames) {
        stats.setRunValue("framesRequested", *options.frames);
    }

    stok::CVarRegistry &cvars = stok::CVarRegistry::global();
    stok::Vfs vfs;
    std::optional<stok::FrameArena>
        frameArena;                      // created once the cvars are loaded; reset every frame
    std::optional<stok::JobSystem> jobs; // ditto: its thread count is a cvar
    std::unique_ptr<stok::GpuDevice>
        gpu; // only with --headless-vulkan or --screenshot until the swapchain exists (Task 2.5)
    stok::RenderView renderView;
    std::string qualityStartSignature; // Task 11.11: the render cvars that are read only at start,
                                       // as they were then
    std::string gradingLutPath;                               // Task 13.2a
    std::shared_ptr<const stok::GradingLut> gradingLut;
    std::function<void()> updateGrading = [] {};              // set once the renderer exists
    bool renderSettingsDirty = false;  // a render.* cvar changed through the settings menu: re-read
                                       // the live ones into renderView
    stok::World world; // entities and the stage schedule (Task 4.1); its systems come with
                       // Tasks 4.2 and 4.3b
    std::vector<stok::MeshDraw> testMeshes;   // the test cube (render.test_cube)
    std::optional<stok::TestScene> testScene; // a named test scene (render.test_scene)
    glm::mat4 testScenePrevious(1.0f); // Task 11.1: its camera's view-projection of the last frame
    int64_t testSceneFrames = 0;
    std::optional<stok::UploadedModel>
        debugModel;           // a cooked model loaded by GUID (render.debug_model, Task 3.3b)
    stok::Camera debugCamera; // render.camera_position / render.camera_target
    std::optional<FlyCamera>
        flyCamera; // Task 3.9: moves debugCamera or the test scene's camera with the input
    float ambient[3] = {0.0f, 0.0f, 0.0f}; // render.ambient (Task 5.2)
    // the light of the scenes that bring none (test cube, debug model, the older test scenes): a
    // sun from the upper left and the front, 3 lux
    const stok::RenderLight defaultSun = {.type = stok::LightType::Directional,
                                          .direction = {0.35f, -0.55f, -0.75f},
                                          .intensity = 3.0f};
    std::unique_ptr<stok::Renderer>
        renderer; // lives exactly as long as the GPU device does; destroyed first
    std::optional<stok::AssetManager> assets; // after the renderer, so it goes first (Task 3.6a)
    stok::ModelRef debugModelRef; // render.debug_model with its materials; keeps the model loaded
                                  // for its entity
    std::optional<stok::SceneRuntime> sceneRuntime; // Task 4.3b: entities -> render list; after the
                                                    // asset manager, so it goes first
    std::optional<stok::SceneLightmaps> sceneLightmaps; // Task 11.9c: the atlases of the scene's
                                                        // baked lightmaps (only with a sidecar)
    std::optional<stok::AnimationRuntime>
        animation; // Task 9.4: Animator components -> skin matrices; after the scene runtime, so it
                   // goes first
    stok::EventBus::Subscription animEventForward; // AnimationEventFired -> the module's events
    std::optional<stok::TypeRegistry>
        typeRegistry;                        // the components scene files can contain (Task 4.4)
    std::optional<stok::SaveGame> saveGames; // Task 9.7: user://saves; made on first use (needs the
                                             // registry), only references
    std::optional<stok::GameModuleHost> gameHost; // the project's game module (Tasks 8.2, 8.3);
                                                  // empty without one or when it was refused
    bool gameHotReload = false;                   // game.hot_reload
    std::optional<stok::DataStore> dataFiles;     // project://data/*.json (Task 8.5); after the
                                                  // registry (its structs), only with a game module
    bool dataHotReload = false;                   // data.hot_reload
    bool particleHotReload = false;
    std::optional<stok::ParticleLibrary> particleLibrary; // project://particles/*.json (Task 11.6);
                                                          // only with a project and no test scene
    std::optional<stok::Localization> localization; // Task 13.8: string tables; outlives the UI and the gameplay facade
    std::optional<stok::game::Gameplay>
        gameplay; // the gameplay facade (Task 8.6): timers, events, sounds; the raycast backend is
                  // physics (Task 9.1), audio is not connected here
    std::optional<stok::NavRuntime>
        nav; // Task 9.9: navmesh from the static colliders, a crowd for the NavAgent entities
    std::optional<stok::PhysicsRuntime>
        physics; // Task 9.1: bodies from Collider/RigidBody components, the Physics stage; set up
                 // before the module
    stok::EventBus::Subscription triggerForward; // physics trigger events -> game events
    std::optional<stok::PlayerRuntime>
        player; // Task 9.2: character controller + camera rig driven by the input actions
    std::unique_ptr<stok::UiRuntime>
        ui; // Task 9.5: RmlUi documents of project://ui; goes before the renderer
    std::unique_ptr<stok::AudioRuntime> audio; // Task 9.3: the mixer (device only in a windowed
                                               // run), sounds.json, listener, footsteps
    std::optional<stok::ActionMap> actionMap;  // project://config/input.json
    std::optional<stok::ActionState> actionState;
    struct MenuState { // Task 9.6: what the façade's menu functions change
        bool open = false;
        bool paused = false;
        bool quit = false;
        std::string rebindAction; // non-empty while the settings menu waits for a key
        bool rebindEndedThisFrame = false;
        int64_t saves = 0;
        int64_t rebinds = 0;
    } menu;
    bool cameraIsRuntimeOnly =
        false; // the player made the camera entity itself (the scene had none): it is not saved
    stok::Entity cameraEntity =
        entt::null; // the camera of the debug model's scene; the fly camera moves it
    stok::TextureRef debugTextureRef; // render.debug_texture
    stok::QuadDraw debugQuad;         //   ... drawn over the whole target
    std::optional<stok::AssetWatcher>
        watcher; // asset.hot_reload (dev builds); stops before the asset manager goes
    const bool presenting =
        !options.headless; // a real window gets a swapchain; headless runs only render offscreen
    const bool useGpu = presenting || options.headlessVulkan || options.screenshot.has_value();

    // A command-line path is either a real path or a virtual one (user://...).
    auto realPath = [&](const fs::path &argument, bool forWrite,
                        std::string *error) -> std::optional<fs::path> {
        if (!isVirtualPath(argument)) {
            return argument;
        }
        return vfs.resolveToDisk(argument.string(), forWrite, error);
    };

    // Task 4.5a: loads a scene file into the world; false (and a message in the log) if it cannot
    // be read
    auto loadSceneFile = [&](const fs::path &path) {
        if (!typeRegistry) {
            typeRegistry.emplace();
            stok::registerBuiltinComponents(*typeRegistry);
        }
        std::string error;
        if (isVirtualPath(path)) { // Task 12.1b: through the Vfs, so the scene can live inside a .stokpak
            const std::string virtualPath = path.generic_string();
            const std::optional<std::string> text = vfs.readText(virtualPath, &error);
            if (!text || !stok::loadSceneFromString(world, *typeRegistry, *text, virtualPath, {}, nullptr, &error)) {
                STOK_LOG_ERROR(Player, "cannot load the scene: {}", error);
                return false;
            }
            return true;
        }
        if (!stok::loadSceneFromFile(world, *typeRegistry, path, {}, nullptr, &error)) {
            STOK_LOG_ERROR(Player, "cannot load the scene: {}", error);
            return false;
        }
        return true;
    };

    // a scene argument: a virtual path stays virtual (it may be inside a .stokpak), a real path stays real
    auto sceneSource = [&](const fs::path &argument, std::string *error) -> std::optional<fs::path> {
        if (isVirtualPath(argument)) {
            if (!vfs.exists(argument.generic_string())) {
                *error = "'" + argument.generic_string() + "' does not exist";
                return std::nullopt;
            }
            return argument;
        }
        return argument;
    };

    // every exit after argument parsing leaves a stats file behind, with the exit code in it
    auto finish = [&](int exitCode) {
        if (options.dumpReference && exitCode == EXIT_SUCCESS) { // Task 13.10
            const std::optional<fs::path> referencePath = realPath(*options.dumpReference, true, nullptr);
            if (!referencePath || !writeReference(*referencePath, cvars)) {
                STOK_LOG_ERROR(Player, "cannot write {}", options.dumpReference->string());
                exitCode = static_cast<int>(EXIT_RUNTIME_FAILURE);
            }
        }
        if (options.saveScene && exitCode == EXIT_SUCCESS && typeRegistry) { // Task 4.5b
            std::string saveError;
            const stok::Entity runtimeCamera =
                cameraIsRuntimeOnly ? cameraEntity : stok::Entity{entt::null};
            if (!stok::saveSceneToFile(
                    world, *typeRegistry,
                    realPath(*options.saveScene, true, &saveError).value_or(*options.saveScene),
                    &saveError, [runtimeCamera](const stok::World &, stok::Entity e) {
                        return e != runtimeCamera;
                    })) {
                STOK_LOG_ERROR(Player, "cannot save the scene: {}", saveError);
                exitCode = EXIT_RUNTIME_FAILURE;
            }
        }
        stats.setRunValue("exitCode", static_cast<int64_t>(exitCode));
        if (flyCamera) {
            flyCamera->publishStats(stats);
        }
        world.publishStats(stats);
        stok::publishSceneSerializationStats(stats);
        stok::publishCrashStats(stats);
        if (typeRegistry) {
            typeRegistry->publishStats(stats);
        }
        if (dataFiles) {
            dataFiles->publishStats(stats);
        }
        if (particleLibrary) {
            particleLibrary->publishStats(stats);
        }
        if (saveGames) {
            saveGames->publishStats(stats);
        }
        if (physics) {
            physics->publishStats(stats);
        }
        if (player) {
            player->publishStats(stats);
        }
        if (nav) {
            nav->publishStats(stats);
        }
        if (audio) {
            if (options.audioDump) {
                std::string dumpError;
                if (!audio->writeDump(options.audioDump->string(), &dumpError)) {
                    STOK_LOG_ERROR(Player, "{}", dumpError);
                    exitCode = EXIT_RUNTIME_FAILURE;
                }
            }
            audio->publishStats(stats);
        }
        if (actionState) {
            stats.setCounter("input.rebinds", menu.rebinds);
            stats.setCounter("menu.saves", menu.saves);
            stats.setCounter("input.actionUpdates", actionState->stats().updates);
            stats.setCounter("input.actionPresses", actionState->stats().buttonPresses);
        }
        if (gameplay) {
            gameplay->publishStats(stats);
        }
        if (gameHost) {
            gameHost->publishStats(stats);
            if (gameHost->module()) {
                gameHost->module()->publishStats(stats);
            }
        }
        stok::publishGameModuleStats(stats);
        if (useGpu) {
            if (assets) {
                const stok::AssetManagerStats assetStats = assets->stats();
                assets->publishStats(stats);
                stats.setCounter(
                    "asset.materials.loaded",
                    assetStats.materials.perState[static_cast<size_t>(stok::AssetState::Ready)]);
                stats.setCounter(
                    "asset.materials.missing",
                    assetStats.materials.perState[static_cast<size_t>(stok::AssetState::Failed)]);
            }
            if (renderer) {
                renderer->reportStats(stats); // counts the fallbacks of the asset manager too
            }
            if (assets) { // before the renderer goes: it owns GPU objects
                if (watcher) {
                    watcher->publishStats(stats);
                }
                watcher.reset();
                if (animation) {
                    animation->publishStats(stats);
                }
                animEventForward = {};
                animation.reset();
                if (sceneRuntime) {
                    sceneRuntime->publishStats(stats);
                }
                sceneRuntime.reset(); // releases its model references
                debugModelRef = {};
                debugTextureRef = {};
                assets.reset();
            }
            if (ui) {
                ui->publishStats(stats);
                ui.reset();
            }
            if (localization) {
                localization->publishStats(stats);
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
        stats.setCounter("vfs.archive.mounts", files.archiveMounts);
        stats.setCounter("vfs.archive.reads", files.archiveReads);
        stats.setCounter("vfs.archive.bytesRead", files.archiveBytesRead);
        stats.setCounter("vfs.archive.hashFailures", files.archiveHashFailures);
        for (int i = 0; i < stok::MEMORY_TAG_COUNT;
             ++i) { // memory per system; tags nobody used are left out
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
            stats.setCounter("frameArena.capacityBytes",
                             static_cast<int64_t>(frameArena->capacity()));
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
    stok::registerAssetCVars(cvars);
    stok::registerGameCVars(cvars);
    stok::registerDataCVars(cvars);
    stok::registerLocalizationCVars(cvars); // Task 13.8
    registerFlyCameraCVars(cvars);
    stok::registerPlayerCVars(cvars);
    stok::registerAudioCVars(cvars);
    stok::registerUiCVars(cvars);
    stok::registerWindowCVars(cvars);
    if (options.dumpReference && !options.bakeLightmaps) {
        stok::registerLightmapCVars(cvars); // normally registered by the bake run only; the manual lists them too
    }
    {
        std::string error;
        if (options.logLevel &&
            !cvars.setFromString("log.level", stok::logLevelName(*options.logLevel),
                                 stok::CVarLayer::Runtime, &error)) {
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

    // Task 9.1: the physics world is the player's; its systems come first in their stages. Without
    // a game module nobody listens to the events.
    physics.emplace(world,
                    stok::gameplayPhysicsConfig()); // Task 9.8: includes the surface names
                                                    // (decision 108: shared with the editor's Play)
    physics->install();
    nav.emplace(world); // Task 9.9: after the physics step, before player_move (which hands the
                        // agents' velocity to their characters)
    nav->install();
    player.emplace(world, *physics); // Task 9.2: its systems run after the physics ones
    player->install();

    // Task 9.11: an exported folder starts without arguments. stok_launch.txt next to the exe holds
    // the project folder (relative to the exe).
    std::optional<fs::path> projectPath = options.project;
    if (!projectPath) {
        std::ifstream launch(executableDirectory(argv[0]) / "stok_launch.txt");
        std::string line;
        if (launch && std::getline(launch, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
                line.pop_back();
            }
            if (!line.empty()) {
                projectPath = executableDirectory(argv[0]) / fs::path(line);
            }
        }
    }
    std::optional<stok::Project> project;
    // Task 12.2: the user folder and the cache folder. A project folder that cannot be written to (an exported game in a read-only
    // install) keeps its cache (cooked data written at run time, the module's private copy) under the user folder instead.
    auto userDirectory = [&]() -> fs::path {
        return options.userDir ? *options.userDir : defaultUserDirectory(project ? project->name() : "player");
    };
    auto cacheDirectory = [&]() -> fs::path {
        if (!project) {
            return userDirectory() / "cache";
        }
        const fs::path folder = project->rootDirectory() / ".cache";
        std::error_code ec;
        fs::create_directories(folder, ec);
        const fs::path probe = folder / ".write_test";
        std::ofstream file(probe, std::ios::binary | std::ios::trunc);
        const bool writable = !ec && file.good();
        file.close();
        fs::remove(probe, ec);
        return writable ? folder : userDirectory() / "cache";
    };
    if (projectPath) {
        stok::ProjectLoadResult loaded = stok::Project::load(*projectPath);
        if (!loaded.project) {
            STOK_LOG_ERROR(Player, "cannot open project: {}", loaded.error);
            return finish(EXIT_INPUT_FILE);
        }
        project = std::move(loaded.project);
        std::printf("stok_player: project: %s (engine %s, start scene %s)\n",
                    project->name().c_str(), project->engineVersion().c_str(),
                    project->startScene().c_str());
        stats.setRunValue("project", project->name());

        // Task 8.2: the game module the project names. Its components go into the registry scene
        // files are read with, its systems into the world before the first tick. A module that is
        // missing or does not match is a logged error; the player carries on without it.
        const fs::path moduleFile =
            stok::findGameModuleFile(*project, {executableDirectory(argv[0])});
        if (!moduleFile.empty()) {
            std::string moduleError;
            typeRegistry.emplace();
            stok::registerBuiltinComponents(*typeRegistry);
            // Task 8.3: loaded from a private copy under project/.cache/modules, so the build may
            // overwrite the original while this runs
            gameplay.emplace(
                world); // before the module: its timer system runs ahead of the module's systems
            gameplay->setDecalLimit(static_cast<size_t>(std::max<int64_t>(
                1, std::get<int64_t>(cvars.info("render.decals.max")->value)))); // Task 11.5
            stok::connectGameplay(*gameplay, &*physics, &*player,
                                  &*nav); // raycast, nav path (look backends too: decision 108)
            stok::connectGameplayPrefabs(*gameplay, world, vfs, [&typeRegistry] { return typeRegistry ? &*typeRegistry : nullptr; });
            triggerForward = stok::forwardPhysicsTriggers(world, *gameplay);
            gameplay->registerSystems();
            stok::game::attachGameplay(world, &*gameplay);
            gameHost.emplace(moduleFile, cacheDirectory() / "modules");
            if (gameHost->load(*typeRegistry, world, &moduleError)) {
                std::printf("stok_player: game module %s: %zu component type(s), %zu system(s)\n",
                            gameHost->module()->name().c_str(),
                            gameHost->module()->componentCount(),
                            gameHost->module()->systemCount());
            }
        }
    }

    // Mount the four schemes. A failed mount is a warning; whatever needs it fails later with a
    // clear message.
    {
        const fs::path userDir = userDirectory();
        const fs::path cacheDir = cacheDirectory();
        std::string error;
        auto mount = [&](std::string_view scheme, const fs::path &folder, bool writable) {
            if (!vfs.mountFolder(scheme, folder, 0, writable, &error)) {
                STOK_LOG_WARN(Player, "{}", error);
            }
        };
        std::error_code engineEc;
        if (fs::is_directory(executableDirectory(argv[0]) / "engine_assets", engineEc)) { // an exported game has them inside its .stokpak
            mount("engine", executableDirectory(argv[0]) / "engine_assets", false);
        }
        if (project) {
            mount("project", project->rootDirectory(), false);
        }
        mount("user", userDir, true);
        mount("cache", cacheDir, true);
        // Task 12.1b: archives. engine.stokpak next to the exe, every *.stokpak in the project folder (sorted: later wins).
        // A loose folder at the same priority still wins, so a file next to the game patches it.
        auto mountArchives = [&](const fs::path &folder, bool onlyEngine) {
            std::error_code ec;
            std::vector<fs::path> paks;
            for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
                if (it->is_regular_file(ec) && it->path().extension() == ".stokpak" &&
                    (!onlyEngine || it->path().filename() == "engine.stokpak")) {
                    paks.push_back(it->path());
                }
            }
            std::sort(paks.begin(), paks.end());
            for (const fs::path &pak : paks) {
                if (!vfs.mountArchive(pak, 0, &error)) {
                    STOK_LOG_ERROR(Player, "{}", error);
                }
            }
        };
        mountArchives(executableDirectory(argv[0]), true);
        if (project) {
            mountArchives(project->rootDirectory(), false);
        }
        stok::setCrashDirectory(userDir / "crashes");
        if (!options.crashTest.empty()) {
            STOK_LOG_WARN(Player, "--crash-test {}: crashing on purpose", options.crashTest);
            stok::triggerTestCrash(options.crashTest);
        }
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
        // the project file's own `fixedTickRate` setting comes first; project.cfg can still
        // override it
        if (const auto tickRate = project->setting("fixedTickRate")) {
            std::string error;
            const auto asCVarValue =
                std::visit([](const auto &v) { return stok::CVarValue(v); }, *tickRate);
            if (!cvars.setValue("sim.tick_rate", asCVarValue, stok::CVarLayer::Project, &error)) {
                STOK_LOG_WARN(Player, "project setting fixedTickRate: {}", error);
            }
        }
        loadLayer("project://config/project.cfg", stok::CVarLayer::Project, false);
    }
    loadLayer("user://user.cfg", stok::CVarLayer::User, false);
    {
        // Task 11.0: the quality preset sits below every config layer, so it can be applied after
        // they are loaded
        std::string error;
        if (!stok::applyQualityPreset(cvars, &error)) {
            STOK_LOG_WARN(Player, "{}", error);
        }
        stats.setRunValue("render.quality",
                          std::get<std::string>(cvars.info("render.quality")->value));
        qualityStartSignature = stok::qualityStartSignature(cvars);
    }

    // the cvar is validated (1 KiB .. 1 GiB), so this cannot fail
    frameArena.emplace(
        static_cast<size_t>(std::get<int64_t>(cvars.info("mem.frame_arena_kib")->value)) * 1024,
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
            input.setGamepadDeadzones(
                static_cast<float>(std::get<double>(cvars.info("input.gamepad_deadzone")->value)),
                static_cast<float>(std::get<double>(cvars.info("input.trigger_deadzone")->value)));
        };
        applyDeadzones();
        cvars.onChange("input.gamepad_deadzone",
                       [applyDeadzones](const stok::CVarValue &) { applyDeadzones(); });
        cvars.onChange("input.trigger_deadzone",
                       [applyDeadzones](const stok::CVarValue &) { applyDeadzones(); });
    }
    // Task 9.2: the project's input map (contexts gameplay / menu); without one the player has no
    // actions and the fly camera stays
    if (project && vfs.exists("project://config/input.json")) {
        std::string actionError;
        const std::optional<std::string> text =
            vfs.readText("project://config/input.json", &actionError);
        actionMap = text
                        ? stok::ActionMap::parse(*text, "project://config/input.json", &actionError)
                        : std::nullopt;
        if (actionMap) {
            if (vfs.exists("user://input.json")) { // Task 9.6: the player's own key bindings
                std::string overrideError;
                const std::optional<std::string> overrideText =
                    vfs.readText("user://input.json", &overrideError);
                if (!overrideText || !actionMap->applyOverrides(*overrideText, "user://input.json",
                                                                &overrideError)) {
                    STOK_LOG_WARN(Player, "key bindings of the user are ignored: {}",
                                  overrideError);
                }
            }
            actionState.emplace(*actionMap);
            player->setActions(&*actionState);
            if (gameplay) {
                gameplay->setActions(&*actionState);
            }
        } else {
            STOK_LOG_ERROR(Player, "input map: {}", actionError);
        }
    }
    // Task 9.3: audio. The mixer always exists; the device only when a window is shown and no dump
    // was asked for, else it renders offline.
    {
        std::string audioError;
        audio = stok::AudioRuntime::create(world, vfs, options.seed, &audioError);
        if (!audio) {
            STOK_LOG_ERROR(Player, "audio: {}", audioError);
            return finish(EXIT_RUNTIME_FAILURE);
        }
        if (project && !audio->loadSounds("project://sounds/sounds.json", &audioError)) {
            STOK_LOG_ERROR(Player, "audio: {}", audioError);
            return finish(EXIT_INPUT_FILE);
        }
        audio->install();
        // Task 13.9: a 3D sound is occluded when the physics world has a solid between it and the listener (the last 0.3 m belong to the source's own surface)
        audio->setOcclusionProbe([&](const glm::vec3 &from, const glm::vec3 &to) {
            const glm::vec3 d = to - from;
            const float len = glm::length(d);
            return physics && len > 0.5f && physics->raycast(from, d / len, len - 0.3f).has_value();
        });
        audio->keepDump(options.audioDump.has_value());
        if (!options.headless && !options.audioDump && !audio->openDevice(&audioError)) {
            STOK_LOG_WARN(Player, "no audio device, the run is silent: {}", audioError);
        }
        stok::AudioRuntime *audioRaw = audio.get();
        player->setFootsteps([audioRaw](const std::string &surface, const glm::vec3 &feet,
                                        bool) { audioRaw->footstep(surface, feet); },
                             audio->footstepStride(false), audio->footstepStride(true));
        if (gameplay) {
            stok::connectGameplayAudio(*gameplay, *audio);
        }
    }
    std::optional<stok::InputTrace> inputTrace;
    if (options.inputTrace) {
        inputTrace.emplace();
    }

    // --- window and main loop ----------------------------------------------------------------
    auto intCVar = [&](const char *name) {
        return std::get<int64_t>(cvars.info(name)->value);
    }; // validated ranges
    std::unique_ptr<stok::Window> window;
    {
        std::string error;
        window = stok::Window::create(
            {.title = project ? "Stokbrot Engine - " + project->name() : "Stokbrot Engine",
             .width = static_cast<int>(intCVar("window.width")),
             .height = static_cast<int>(intCVar("window.height")),
             .resizable = true,
             .headless = options.headless,
             .vulkan = presenting,
             // hidden until the first frame is out: no grey "Not Responding" window during init
             .hidden = presenting && !options.headless},
            &error);
        if (!window) {
            STOK_LOG_ERROR(Player, "{}", error);
            return finish(EXIT_RUNTIME_FAILURE);
        }
        stats.setRunValue("videoDriver", window->videoDriver());
    }
    { // Task 9.6: the display mode and the size follow their cvars, also while the game runs
        stok::DisplayMode mode = stok::DisplayMode::Windowed;
        stok::displayModeFromName(std::get<std::string>(cvars.info("window.display_mode")->value),
                                  &mode); // validated
        if (mode != stok::DisplayMode::Windowed) {
            window->setDisplayMode(mode);
        }
        cvars.onChange("window.display_mode", [&window](const stok::CVarValue &value) {
            stok::DisplayMode changed = stok::DisplayMode::Windowed;
            if (stok::displayModeFromName(std::get<std::string>(value), &changed)) {
                window->setDisplayMode(changed);
            }
        });
        const auto applySize = [&window, &cvars] {
            window->setSize(
                static_cast<int>(std::get<int64_t>(cvars.info("window.width")->value)),
                static_cast<int>(std::get<int64_t>(cvars.info("window.height")->value)));
        };
        cvars.onChange("window.width", [applySize](const stok::CVarValue &) { applySize(); });
        cvars.onChange("window.height", [applySize](const stok::CVarValue &) { applySize(); });
    }
    // Task 9.7: the save game service needs the component registry, which exists once a scene or a
    // module was loaded
    auto saves = [&]() -> stok::SaveGame * {
        if (!saveGames && typeRegistry) {
            saveGames.emplace(world, *typeRegistry, vfs);
        }
        return saveGames ? &*saveGames : nullptr;
    };
    // Task 9.6: what a menu may ask of the program (façade SystemBackend)
    if (gameplay) {
        gameplay->setSystemBackend(
            {.uiEvents = [&ui] { return ui ? ui->takeEvents() : std::vector<std::string>(); },
             .setting = [&cvars,
                         signature = &qualityStartSignature](std::string_view name) -> std::string {
                 if (name == "render.quality") { // Task 11.11: the level, or "custom" when single
                                                 // cvars deviate
                     return stok::qualityIsCustom(cvars)
                                ? std::string("custom")
                                : std::get<std::string>(cvars.info("render.quality")->value);
                 }
                 if (name == "render.quality.restart") { // "true" when a cvar that is read only at
                                                         // start differs from the running value
                     return stok::qualityStartSignature(cvars) != *signature ? "true" : "false";
                 }
                 const std::optional<stok::CVarInfo> info = cvars.info(name);
                 return info ? cvarText(info->value) : std::string();
             },
             .setSetting =
                 [&cvars, &renderSettingsDirty](std::string_view name, std::string_view value) {
                     std::string error;
                     if (name.starts_with("render.")) {
                         renderSettingsDirty = true;
                     }
                     if (name ==
                         "render.quality") { // Task 11.11: a level applies its whole column at once
                         stok::QualityLevel level = stok::QualityLevel::High;
                         if (!stok::parseQualityLevel(std::string(value), &level, &error) ||
                             !stok::setQualityLevel(cvars, level, &error)) {
                             STOK_LOG_WARN(Player, "setting render.quality = {} refused: {}", value,
                                           error);
                             return false;
                         }
                         return true;
                     }
                     if (!cvars.exists(name) ||
                         !cvars.setFromString(name, value, stok::CVarLayer::User, &error)) {
                         STOK_LOG_WARN(Player, "setting {} = {} refused: {}", name, value, error);
                         return false;
                     }
                     return true;
                 },
             .saveSettings =
                 [&] {
                     std::string error;
                     if (!vfs.writeFile("user://user.cfg", cvars.saveText(), &error)) {
                         STOK_LOG_WARN(Player, "cannot save user://user.cfg: {}", error);
                     }
                     if (actionMap &&
                         !vfs.writeFile("user://input.json", actionMap->overridesJson(), &error)) {
                         STOK_LOG_WARN(Player, "cannot save user://input.json: {}", error);
                     }
                     ++menu.saves;
                 },
             .setMenuOpen =
                 [&](bool open, bool pause) {
                     menu.open = open;
                     menu.paused = open && pause;
                     if (actionState) {
                         actionState->setContextEnabled("menu", open);
                     }
                     if (window && !options.relativeMouse && player->hasRig()) {
                         window->setRelativeMouseMode(
                             !open); // mouse look needs the pointer, a menu gives it back
                     }
                 },
             .quit = [&] { menu.quit = true; },
             .beginRebind =
                 [&](std::string_view action) { menu.rebindAction = std::string(action); },
             .rebinding = [&] { return !menu.rebindAction.empty() || menu.rebindEndedThisFrame; },
             .bindingName =
                 [&](std::string_view action) {
                     return actionMap ? actionMap->primaryBindingName(action) : std::string();
                 },
             .resetBindings =
                 [&] {
                     if (actionMap) {
                         actionMap->resetBindings();
                     }
                 },
             .saveGame =
                 [&](std::string_view slot, std::string_view level, const std::map<std::string, std::string> &progress) {
                     if (!saves()) {
                         return false;
                     }
                     std::string error;
                     const bool ok = saveGames->save(
                         slot,
                         {.level = std::string(level), .progress = progress},
                         &error);
                     if (!ok) {
                         STOK_LOG_WARN(Player, "cannot save slot {}: {}", slot, error);
                     }
                     return ok;
                 },
             .loadGame =
                 [&](std::string_view slot, std::map<std::string, std::string> *progress) {
                     if (!saves()) {
                         return false;
                     }
                     std::string error;
                     stok::SaveData data;
                     if (!saveGames->load(slot, &data, &error)) {
                         STOK_LOG_WARN(Player, "cannot load slot {}: {}", slot, error);
                         return false;
                     }
                     *progress = std::move(data.progress);
                     return true;
                 },
             .hasSave = [&](std::string_view slot) { return saves() && saveGames->exists(slot); },
             .saveLevel = [&](std::string_view slot) {
                 std::string error;
                 const std::optional<stok::SaveHeader> header = saves() ? saveGames->header(slot, &error) : std::nullopt;
                 return header ? header->level : std::string();
             }});
    }
    if (options.relativeMouse) {
        const bool on = window->setRelativeMouseMode(true);
        stats.setRunValue("relativeMouse", on);
        STOK_LOG_INFO(Player, "relative mouse mode {}",
                      on ? "on: the pointer is captured, motion is raw"
                         : "refused by the video driver");
    }

    if (useGpu) {
        std::string error;
        if (char *fail = nullptr; _dupenv_s(&fail, nullptr, "STOK_TEST_FAIL_GPU") == 0 && fail && fail[0] == '1') { // test hook for the first-launch check
            const std::string message = "No Vulkan 1.3 graphics device was found. Update the graphics driver and try again.";
            std::fprintf(stderr, "stok_player: %s\n", message.c_str());
            stok::showFatalMessage("Stokbrot cannot start", message);
            return finish(EXIT_NOT_AVAILABLE);
        }
        gpu = stok::GpuDevice::create(
            {.appName = project ? project->name() : "Stokbrot Player",
             .validation = std::get<bool>(cvars.info("gpu.validation")->value),
             .syncValidation = std::get<bool>(cvars.info("gpu.sync_validation")->value),
             .window = presenting ? window.get() : nullptr,
             .simulateMissingFeature =
                 std::get<std::string>(cvars.info("gpu.simulate_missing_feature")->value)},
            &error);
        if (!gpu) {
            STOK_LOG_ERROR(Player, "cannot create the GPU device: {}", error);
            if (presenting) { // a real window: tell the player what is missing
                stok::showFatalMessage("Stokbrot cannot start", "The graphics device could not be set up:\n" + error);
            }
            return finish(EXIT_RUNTIME_FAILURE);
        }
        const stok::GpuDeviceInfo &device = gpu->info();
        stats.setRunValue("gpu.device", device.name);
        stats.setRunValue("gpu.type", device.type);
        stats.setRunValue("gpu.apiVersion", device.apiVersion);
        stats.setRunValue("gpu.driver", device.driver);
        stats.setRunValue("gpu.validation", device.validation);
        stats.setRunValue("gpu.sync_validation", device.syncValidation);

        renderer = stok::Renderer::create(
            *gpu,
            {.width = static_cast<uint32_t>(std::get<int64_t>(cvars.info("render.width")->value)),
             .height = static_cast<uint32_t>(std::get<int64_t>(cvars.info("render.height")->value)),
             .vfs = &vfs,
             .ui = std::get<bool>(cvars.info("render.ui")->value) ||
                   std::get<bool>(cvars.info("perf.overlay")->value),
             .uiLayer = project.has_value(),
             .shadowMapSize =
                 static_cast<uint32_t>(std::get<int64_t>(cvars.info("render.shadow.size")->value)),
             .shadowAtlasSize = static_cast<uint32_t>(
                 std::get<int64_t>(cvars.info("render.shadow.atlas_size")->value)),
             .shadowAtlasTile = static_cast<uint32_t>(
                 std::get<int64_t>(cvars.info("render.shadow.atlas_tile")->value))},
            &error);
        if (!renderer) {
            STOK_LOG_ERROR(Player, "cannot create the renderer: {}", error);
            return finish(EXIT_RUNTIME_FAILURE);
        }
        if (project) { // Task 13.8: string tables (a project without project://loc simply has none)
            localization.emplace(vfs);
            if (const auto fallback = project->setting("fallbackLanguage"); fallback && std::holds_alternative<std::string>(*fallback)) {
                localization->setFallbackLanguage(std::get<std::string>(*fallback));
            }
            const auto applyLanguage = [&localization](const std::string &wanted) {
                const std::string language = wanted.empty() ? localization->fallbackLanguage() : wanted;
                if (!localization->languages().empty() || !wanted.empty()) {
                    std::string locError;
                    if (!localization->setLanguage(language, &locError) && language != localization->fallbackLanguage()) {
                        localization->setLanguage(localization->fallbackLanguage(), &locError); // an unknown language falls back
                    }
                }
            };
            applyLanguage(std::get<std::string>(cvars.info("game.language")->value));
            cvars.onChange("game.language", [applyLanguage](const stok::CVarValue &value) { applyLanguage(std::get<std::string>(value)); });
            if (gameplay) {
                gameplay->setLocalization(&*localization);
            }
        }
        if (project) { // Task 9.5: the game UI (documents of project://ui; none is fine)
            ui = stok::UiRuntime::create(*renderer, vfs, &error);
            if (!ui) {
                STOK_LOG_ERROR(Player, "cannot start the game UI: {}", error);
                return finish(EXIT_RUNTIME_FAILURE);
            }
            ui->setScale(static_cast<float>(std::get<double>(cvars.info("ui.scale")->value)));
            ui->setLocalization(&*localization); // Task 13.8
            cvars.onChange("ui.scale", [&ui](const stok::CVarValue &value) {
                ui->setScale(static_cast<float>(std::get<double>(value)));
            });
            if (gameplay) {
                stok::UiRuntime *uiRaw = ui.get();
                gameplay->setUiBackend(
                    {.show = [uiRaw](std::string_view d) { uiRaw->show(d); },
                     .hide = [uiRaw](std::string_view d) { uiRaw->hide(d); },
                     .setText = [uiRaw](std::string_view d, std::string_view id,
                                        std::string_view t) { uiRaw->setText(d, id, t); },
                     .setValue = [uiRaw](std::string_view d, std::string_view id,
                                         float v) { uiRaw->setValue(d, id, v); }});
            }
        }
        // validated by the cvar, so this cannot fail
        stok::parseClearColor(std::get<std::string>(cvars.info("render.clear_color")->value),
                              renderView.clearColor, nullptr);
        renderView.drawTestTriangle = std::get<bool>(cvars.info("render.test_triangle")->value);
        if (std::get<bool>(cvars.info("render.ui_test_window")->value)) {
            renderView.ui = [] { stok::drawUiTestWindow(); };
        } else if (std::get<bool>(cvars.info("render.ui")->value)) {
            // Task 5.10: the overlay's debug view dropdown (takes effect on the next frame)
            renderView.ui = [&renderView] { stok::drawDebugViewWindow(&renderView.debugView); };
        }
        if (std::get<bool>(cvars.info("perf.overlay")->value)) {
            // Task 10.0: the performance overlay; perf.overlay_freeze shows fixed synthetic numbers
            // (golden image)
            const bool freeze = std::get<bool>(cvars.info("perf.overlay_freeze")->value);
            std::function<void()> previous = std::move(renderView.ui);
            auto frozen = std::make_shared<stok::PerfRecorder>(stok::makeFrozenPerfRecorder());
            renderView.ui = [previous = std::move(previous), freeze, frozen, &perf] {
                if (previous) {
                    previous();
                }
                stok::drawPerfOverlay(freeze ? *frozen : perf);
            };
        }
        if (std::get<bool>(cvars.info("render.test_cube")->value)) {
            const stok::MeshHandle cube =
                renderer->createMesh(stok::makeColorCube(), "test_cube", &error);
            if (cube.isNull()) {
                STOK_LOG_ERROR(Player, "cannot create the test cube: {}", error);
                return finish(EXIT_RUNTIME_FAILURE);
            }
            testMeshes.push_back({.mesh = cube, .axisColors = true});
        }
        if (const std::string sceneName =
                std::get<std::string>(cvars.info("render.test_scene")->value);
            !sceneName.empty()) {
            testScene.emplace();
            if (!stok::buildTestScene(*renderer, sceneName, &*testScene, &error)) {
                STOK_LOG_ERROR(Player, "cannot build the test scene: {}", error);
                return finish(EXIT_RUNTIME_FAILURE);
            }
        }
    }
    if (renderer) {
        // validated by the cvars, so these cannot fail
        stok::parseDebugView(std::get<std::string>(cvars.info("render.debug_view")->value),
                             &renderView.debugView, nullptr);
        stok::parseVec3(std::get<std::string>(cvars.info("render.ambient")->value), ambient,
                        nullptr);
        renderView.exposure =
            static_cast<float>(std::get<double>(cvars.info("render.exposure")->value));
        renderView.depthPrepass = std::get<bool>(cvars.info("render.depth_prepass")->value);
        renderView.gpuScene = std::get<bool>(cvars.info("render.gpu_scene")->value);
        renderView.cull = std::get<bool>(cvars.info("render.cull")->value);
        renderView.gpuCull = std::get<bool>(cvars.info("render.gpu_cull")->value);
        renderView.occlusion = std::get<bool>(cvars.info("render.occlusion")->value);
        renderView.meshlets = std::get<bool>(cvars.info("render.meshlets")->value);
        renderView.motionVectors = std::get<bool>(cvars.info("render.motion_vectors")->value);
        renderView.clustered = std::get<bool>(cvars.info("render.clustered")->value);
        renderView.decals = std::get<bool>(cvars.info("render.decals")->value);
        renderView.particles = std::get<bool>(cvars.info("render.particles")->value);
        renderView.gtao = std::get<bool>(cvars.info("render.gtao")->value);
        renderView.reflectionProbes =
            std::get<bool>(cvars.info("render.reflection_probes")->value);            // Task 11.8a
        renderView.lightmaps = std::get<bool>(cvars.info("render.lightmaps")->value); // Task 11.9c
        renderView.ssr = std::get<bool>(cvars.info("render.ssr")->value);             // Task 11.8b
        renderView.ssrMaxSteps = static_cast<uint32_t>(std::clamp<int64_t>(
            std::get<int64_t>(cvars.info("render.ssr.max_steps")->value), 4, 256));
        renderView.ssrThickness =
            static_cast<float>(std::get<double>(cvars.info("render.ssr.thickness")->value));
        renderView.ssrIntensity =
            static_cast<float>(std::get<double>(cvars.info("render.ssr.intensity")->value));
        renderView.fog = std::get<bool>(cvars.info("render.fog")->value); // Task 11.10
        renderView.fogDensity =
            static_cast<float>(std::get<double>(cvars.info("render.fog.density")->value));
        renderView.fogHeight =
            static_cast<float>(std::get<double>(cvars.info("render.fog.height")->value));
        renderView.fogHeightFalloff =
            static_cast<float>(std::get<double>(cvars.info("render.fog.height_falloff")->value));
        renderView.fogAnisotropy =
            static_cast<float>(std::get<double>(cvars.info("render.fog.anisotropy")->value));
        renderView.fogMaxDistance =
            static_cast<float>(std::get<double>(cvars.info("render.fog.max_distance")->value));
        stok::parseFogColor(std::get<std::string>(cvars.info("render.fog.color")->value),
                            renderView.fogColor, nullptr);
        renderView.gtaoRadius =
            static_cast<float>(std::get<double>(cvars.info("render.gtao.radius")->value));
        renderView.gtaoIntensity =
            static_cast<float>(std::get<double>(cvars.info("render.gtao.intensity")->value));
        renderView.particleCapacity = static_cast<uint32_t>(std::clamp<int64_t>(
            std::get<int64_t>(cvars.info("render.particles.max")->value), 64, 131072));
        renderView.decalLimit = static_cast<uint32_t>(std::clamp<int64_t>(
            std::get<int64_t>(cvars.info("render.decals.max")->value), 1, stok::MAX_DECALS));
        renderView.jitter = std::get<bool>(cvars.info("render.jitter")->value);
        renderView.fx.dof = std::get<bool>(cvars.info("render.dof")->value); // Task 13.2b
        renderView.fx.dofSamples = static_cast<uint32_t>(
            std::clamp<int64_t>(std::get<int64_t>(cvars.info("render.dof.samples")->value), 8, 64));
        renderView.fx.dofMaxRadius =
            static_cast<float>(std::get<double>(cvars.info("render.dof.max_radius")->value));
        renderView.fx.motionBlur = std::get<bool>(cvars.info("render.motion_blur")->value);
        renderView.fx.motionBlurSamples = static_cast<uint32_t>(std::clamp<int64_t>(
            std::get<int64_t>(cvars.info("render.motion_blur.samples")->value), 4, 64));
        renderView.fx.shutter =
            static_cast<float>(std::get<double>(cvars.info("render.motion_blur.shutter")->value));
        renderView.fx.motionBlurMax =
            static_cast<float>(std::get<double>(cvars.info("render.motion_blur.max")->value));
        renderView.taa = std::get<bool>(cvars.info("render.taa")->value);
        renderView.taaCurrentWeight =
            static_cast<float>(std::get<double>(cvars.info("render.taa.weight")->value));
        renderView.renderScale =
            static_cast<float>(std::get<double>(cvars.info("render.scale")->value));
        renderView.sharpness =
            static_cast<float>(std::get<double>(cvars.info("render.sharpness")->value));
        renderView.lodBias =
            static_cast<float>(std::get<double>(cvars.info("render.lod_bias")->value));
        renderView.lodForce =
            static_cast<int>(std::get<int64_t>(cvars.info("render.lod_force")->value));
        renderView.shadow = {
            .enabled = std::get<bool>(cvars.info("render.shadow")->value),
            .distance =
                static_cast<float>(std::get<double>(cvars.info("render.shadow.distance")->value)),
            .splitLambda =
                static_cast<float>(std::get<double>(cvars.info("render.shadow.lambda")->value)),
            .normalBiasTexels = static_cast<float>(
                std::get<double>(cvars.info("render.shadow.normal_bias")->value)),
            .depthBiasMeters =
                static_cast<float>(std::get<double>(cvars.info("render.shadow.depth_bias")->value)),
            .pcfRadius =
                static_cast<int>(std::get<int64_t>(cvars.info("render.shadow.pcf")->value)),
            .stabilize = std::get<bool>(cvars.info("render.shadow.stabilize")->value),
            .atlasBudget = static_cast<int>(
                std::get<int64_t>(cvars.info("render.shadow.atlas_budget")->value)),
            .showAtlas = std::get<bool>(cvars.info("render.shadow.atlas_view")->value)};
        renderView.countOverdraw = std::get<bool>(cvars.info("render.overdraw")->value);
        // Task 5.8: the post chain (exposure, bloom, tonemapper) on lit views; the frame loop sets
        // the delta time
        renderView.post.enabled = std::get<bool>(cvars.info("render.post")->value);
        stok::parseTonemap(std::get<std::string>(cvars.info("render.tonemap")->value),
                           &renderView.post.tonemap, nullptr);
        renderView.post.exposureEv =
            static_cast<float>(std::get<double>(cvars.info("render.exposure.ev")->value));
        renderView.post.autoExposure = std::get<bool>(cvars.info("render.exposure.auto")->value);
        renderView.post.adaptationSpeed =
            static_cast<float>(std::get<double>(cvars.info("render.exposure.speed")->value));
        renderView.post.bloomStrength =
            static_cast<float>(std::get<double>(cvars.info("render.bloom.strength")->value));
        // Task 13.2a (decision 125): color grading from the cvars, blended with the PostVolume boxes around the camera
        updateGrading = [&] {
            STOK_PROFILE_ZONE("grading");
            auto number = [&](const char *name) { return static_cast<float>(std::get<double>(cvars.info(name)->value)); };
            auto vector = [&](const char *name) {
                float v[3] = {0, 0, 0};
                stok::parseVec3(std::get<std::string>(cvars.info(name)->value), v, nullptr);
                return glm::vec3(v[0], v[1], v[2]);
            };
            stok::ColorGrading base;
            base.enabled = std::get<bool>(cvars.info("render.grading.enabled")->value);
            base.temperature = number("render.grading.temperature");
            base.tint = number("render.grading.tint");
            base.contrast = number("render.grading.contrast");
            base.saturation = number("render.grading.saturation");
            base.lutStrength = number("render.grading.lut_strength");
            base.lift = vector("render.grading.lift");
            base.gamma = vector("render.grading.gamma");
            base.gain = vector("render.grading.gain");
            const std::string lutPath = std::get<std::string>(cvars.info("render.grading.lut")->value);
            if (lutPath != gradingLutPath) {
                gradingLutPath = lutPath;
                gradingLut.reset();
                if (!lutPath.empty()) {
                    std::string error;
                    const std::optional<std::string> text = vfs.readText(lutPath, &error);
                    stok::GradingLut parsed;
                    if (text && stok::parseCubeLut(*text, &parsed, &error)) {
                        gradingLut = std::make_shared<const stok::GradingLut>(std::move(parsed));
                    } else {
                        STOK_LOG_WARN(Player, "render.grading.lut '{}': {}", lutPath, error);
                    }
                }
            }
            base.lut = gradingLut;
            const glm::vec3 eye(renderView.list.camera.position[0], renderView.list.camera.position[1],
                                renderView.list.camera.position[2]);
            stok::ColorGrading result = base;
            for (const stok::RenderPostVolume &volume : renderView.list.postVolumes) {
                const float weight = stok::boxVolumeWeight(volume.model, volume.blendDistance, eye);
                if (weight > 0.0f) {
                    stok::ColorGrading target = volume.grading;
                    target.lut = result.lut;
                    target.lutStrength = result.lutStrength;
                    result = stok::blendGrading(result, target, weight);
                }
            }
            renderView.post.grading = result;
        };
        {
            // Task 5.7: the environment light; an HDRI is read and decoded here, once (a failure is
            // logged and the player runs without it)
            std::string hdriPath;
            stok::parseEnvironment(std::get<std::string>(cvars.info("render.environment")->value),
                                   &renderView.environment, &hdriPath, nullptr);
            stok::parseVec3(std::get<std::string>(cvars.info("render.environment.sun")->value),
                            renderView.environment.sunDirection, nullptr);
            renderView.environment.intensity = static_cast<float>(
                std::get<double>(cvars.info("render.environment.intensity")->value));
            renderView.environment.showBackground =
                std::get<bool>(cvars.info("render.environment.background")->value);
            if (renderView.environment.mode == stok::EnvironmentMode::Hdri) {
                std::string hdriError;
                auto bytes = vfs.readFile(hdriPath, &hdriError);
                auto image = std::make_shared<stok::HdrImage>();
                if (!bytes || !stok::decodeRadianceHdr(*bytes, image.get(), &hdriError)) {
                    STOK_LOG_ERROR(Player, "cannot load the environment {}: {}", hdriPath,
                                   hdriError);
                    renderView.environment.mode = stok::EnvironmentMode::Off;
                } else {
                    renderView.environment.hdri = std::move(image);
                }
            }
        }
        float position[3], target[3];
        stok::parseVec3(std::get<std::string>(cvars.info("render.camera_position")->value),
                        position, nullptr);
        stok::parseVec3(std::get<std::string>(cvars.info("render.camera_target")->value), target,
                        nullptr);
        debugCamera.position = {position[0], position[1], position[2]};
        debugCamera.target = {target[0], target[1], target[2]};
        auto ensureAssets = [&] { // the asset manager, once something wants an asset
            if (assets) {
                return;
            }
            stok::AssetManagerConfig config;
            config.uploadBudgetBytes =
                std::get<int64_t>(cvars.info("asset.upload_budget_kb")->value) * 1024;
            if (std::get<bool>(cvars.info("asset.async")->value)) {
                config.jobs = &*jobs;
            }
            assets.emplace(*renderer, vfs, config);
            cvars.onChange("asset.upload_budget_kb", [&assets](const stok::CVarValue &value) {
                if (assets) {
                    assets->setUploadBudget(std::get<int64_t>(value) * 1024);
                }
            });
        };
        if (const std::string text = std::get<std::string>(cvars.info("render.debug_model")->value);
            !text.empty()) {
            std::string error;
            const std::optional<stok::Guid> guid = stok::Guid::parse(text);
            const bool withMaterials = std::get<bool>(cvars.info("render.model_materials")->value);
            if (!guid) {
                STOK_LOG_ERROR(Player,
                               "cannot load the debug model: render.debug_model is not a GUID: {}",
                               text);
                return finish(EXIT_RUNTIME_FAILURE);
            }
            if (withMaterials) {
                ensureAssets();
                debugModelRef = assets->loadModel(*guid);
                assets->finishLoading(); // the screenshot runs want the whole model; a game would
                                         // keep drawing the fallback meanwhile
                if (!debugModelRef.ready()) {
                    STOK_LOG_ERROR(Player, "cannot load the debug model: {}",
                                   debugModelRef.error());
                    return finish(EXIT_RUNTIME_FAILURE);
                }
                // the model and the camera become entities; the extraction builds the render list
                // from them
                sceneRuntime.emplace(world, *assets);
                sceneRuntime->install();
                const stok::Entity model = world.create();
                world.registry().emplace<stok::Transform>(model);
                world.registry().emplace<stok::MeshRenderer>(model,
                                                             stok::MeshRenderer{.model = *guid});
                cameraEntity = world.create();
                world.registry().emplace<stok::Transform>(
                    cameraEntity, stok::fromMatrix(glm::inverse(stok::cameraView(debugCamera))));
                world.registry().emplace<stok::CameraComponent>(cameraEntity);
            } else {
                // render.model_materials=false: the debug palette, straight from the cooked model
                const std::optional<stok::ModelData> model =
                    stok::loadCookedModel(vfs, *guid, &error);
                debugModel.emplace();
                if (!model || !stok::uploadModel(*renderer, *model, text, &*debugModel, &error)) {
                    STOK_LOG_ERROR(Player, "cannot load the debug model: {}", error);
                    return finish(EXIT_RUNTIME_FAILURE);
                }
            }
        }
        if (const std::string text =
                std::get<std::string>(cvars.info("render.debug_texture")->value);
            !text.empty()) {
            const std::optional<stok::Guid> guid = stok::Guid::parse(text);
            if (!guid) {
                STOK_LOG_ERROR(
                    Player, "cannot load the debug texture: render.debug_texture is not a GUID: {}",
                    text);
                return finish(EXIT_RUNTIME_FAILURE);
            }
            ensureAssets();
            debugTextureRef = assets->loadTexture(*guid);
            assets->finishLoading();
            if (!debugTextureRef.ready()) {
                STOK_LOG_ERROR(Player, "cannot load the debug texture: {}",
                               debugTextureRef.error());
                return finish(EXIT_RUNTIME_FAILURE);
            }
            debugQuad.model[0] = debugQuad.model[5] =
                2.0f;                   // the unit quad (+-0.5) over the whole target (+-1) ...
            debugQuad.model[14] = 0.5f; // ... at a depth the reversed-Z test passes
        }
        // Task 4.5a: a scene file. --scene always loads; the project's start scene only when
        // nothing else was asked to be shown
        std::optional<fs::path> scenePath;
        std::string sceneError;
        if (options.scene) {
            scenePath = sceneSource(*options.scene, &sceneError);
            if (!scenePath) {
                STOK_LOG_ERROR(Player, "cannot open the scene: {}", sceneError);
                return finish(EXIT_RUNTIME_FAILURE);
            }
        } else if (project &&
                   std::get<std::string>(cvars.info("render.debug_model")->value).empty() &&
                   !testScene && testMeshes.empty() && !debugTextureRef.valid()) {
            const fs::path start = "project://" + project->startScene(); // Task 12.1b: loose or inside a .stokpak
            if (vfs.exists(start.generic_string())) {
                scenePath = start;
            }
        }
        if (scenePath) {
            ensureAssets();
            if (!sceneRuntime) {
                sceneRuntime.emplace(world, *assets);
                sceneRuntime->install();
            }
            if (!animation) {
                animation.emplace(world, *assets, vfs);
                animation->install();
                // Task 13.3c: FootIK finds the ground with the physics world (a ray that starts inside the entity's own capsule does not hit it)
                animation->setPhysics([&]() -> stok::PhysicsWorld * { return physics ? physics->physics() : nullptr; });
                animation->setGroundProbe([&](const glm::vec3 &origin, float maxDistance, glm::vec3 &position, glm::vec3 &normal) {
                    if (!physics) {
                        return false;
                    }
                    const auto hit = physics->raycast(origin, glm::vec3(0.0f, -1.0f, 0.0f), maxDistance);
                    if (!hit) {
                        return false;
                    }
                    position = hit->point;
                    normal = hit->normal;
                    return true;
                });
                animEventForward = world.events().subscribe<stok::AnimationEventFired>(
                    [&](const stok::AnimationEventFired &event) {
                        if (gameplay) {
                            gameplay->emit(event.name,
                                           static_cast<stok::game::EntityId>(event.entity));
                        }
                    });
            }
            if (!loadSceneFile(*scenePath)) {
                return finish(EXIT_RUNTIME_FAILURE);
            }
            if (gameplay) {
                stok::game::setCurrentLevel(world, levelName(project ? project->rootDirectory() : fs::path(), *scenePath));
            }
            stok::updateTransforms(world);
            // Task 11.9c: the scene's baked lightmaps (only with render.lightmaps on and a sidecar
            // next to the scene; otherwise nothing is created)
            if (renderer && std::get<bool>(cvars.info("render.lightmaps")->value)) {
                const fs::path sidecar = stok::SceneLightmaps::sidecarPath(*scenePath);
                std::error_code sidecarError;
                const bool sidecarVirtual = isVirtualPath(sidecar);
                if (sidecarVirtual ? vfs.exists(sidecar.generic_string()) : fs::exists(sidecar, sidecarError)) {
                    assets->setLightmapUvs(true); // before the models are asked for
                    sceneLightmaps.emplace(*assets);
                    std::string lightmapError;
                    if (!(sidecarVirtual ? sceneLightmaps->load(vfs, sidecar.generic_string(), &lightmapError)
                                         : sceneLightmaps->load(sidecar, &lightmapError))) {
                        sceneLightmaps.reset();
                        assets->setLightmapUvs(false);
                    }
                }
            }
            sceneRuntime->resolveModels();
            assets->finishLoading(); // the screenshot runs want the whole scene; a game would keep
                                     // drawing fallbacks meanwhile
            for (auto [entity, camera, wt] :
                 world.registry().view<stok::CameraComponent, stok::WorldTransform>().each()) {
                if (camera.active) {
                    cameraEntity = entity;
                    const glm::vec3 eye(wt.world[3]);
                    const glm::vec3 forward =
                        glm::normalize(glm::vec3(wt.world * glm::vec4(0.0f, 0.0f, -1.0f, 0.0f)));
                    debugCamera.position = eye;
                    debugCamera.target = eye + forward;
                    break;
                }
            }
            if (cameraEntity == entt::null) { // a scene without a camera is seen from
                                              // render.camera_position / render.camera_target
                cameraEntity = world.create();
                world.registry().emplace<stok::Transform>(
                    cameraEntity, stok::fromMatrix(glm::inverse(stok::cameraView(debugCamera))));
                world.registry().emplace<stok::CameraComponent>(cameraEntity);
                cameraIsRuntimeOnly = true;
            }
        }
        if (std::get<bool>(cvars.info("asset.hot_reload")->value)) {
#if STOK_DEVELOPMENT
            if (!project) {
                STOK_LOG_WARN(Player, "asset.hot_reload needs --project: nothing to watch");
            } else if (std::string watchError; !vfs.resolveToDisk("project://assets", false, &watchError)) {
                STOK_LOG_WARN(Player, "asset.hot_reload: nothing to watch ({})", watchError); // the assets are inside a .stokpak
            } else {
                ensureAssets();
                fs::path cooker = std::get<std::string>(cvars.info("asset.cooker_path")->value);
                if (cooker.empty()) {
                    cooker = executableDirectory(argv[0]) / "stok_cooker.exe";
                }
                watcher.emplace(vfs, stok::AssetWatcherConfig{
                                         .cookerExe = cooker,
                                         .projectFolder = project->rootDirectory(),
                                         .intervalMs = std::get<int64_t>(
                                             cvars.info("asset.watch_interval_ms")->value)});
            }
#else
            STOK_LOG_WARN(Player, "asset.hot_reload is only available in development builds");
#endif
        }
    }
    if (gpu && gpu->hasSwapchain()) { // the present mode follows its cvar, also while the game runs
        auto applyPresentMode = [&] {
            stok::GpuPresentMode mode = stok::GpuPresentMode::Fifo;
            stok::gpuPresentModeFromName(
                std::get<std::string>(cvars.info("gpu.present_mode")->value), &mode); // validated
            gpu->setPresentMode(mode);
        };
        applyPresentMode();
        cvars.onChange("gpu.present_mode",
                       [applyPresentMode](const stok::CVarValue &) { applyPresentMode(); });
    }

    stok::FrameClock clock({.tickRate = static_cast<int>(intCVar("sim.tick_rate")),
                            .maxFrameNanoseconds = intCVar("sim.max_frame_time_ms") * 1'000'000});
    const int64_t fixedDtNanoseconds = options.fixedDt ? std::llround(*options.fixedDt * 1e9) : 0;
    if (options.fixedDt) {
        stats.setRunValue("fixedDtNanoseconds", fixedDtNanoseconds);
    }

    if (!renderer && options.scene) { // no GPU: the entities only (tests and tools)
        std::string sceneError;
        const std::optional<fs::path> scenePath = sceneSource(*options.scene, &sceneError);
        if (!scenePath || !loadSceneFile(*scenePath)) {
            STOK_LOG_ERROR(Player, "cannot open the scene: {}", sceneError);
            return finish(EXIT_RUNTIME_FAILURE);
        }
        if (gameplay) {
            stok::game::setCurrentLevel(world, levelName(project ? project->rootDirectory() : fs::path(), *scenePath));
        }
    }

    std::signal(SIGINT, onInterrupt);

    using Clock = std::chrono::steady_clock;
    int64_t renderedFrames = 0; // frames that simulated and drew; --frames counts these
    auto frameDeadline = std::chrono::steady_clock::now(); // render.max_fps
    auto lastRelease = frameDeadline;
    std::vector<double>
        limiterIntervalsUs; // time between two releases of the limiter, for the stats
    int64_t skippedFrames =
        0; // loop iterations spent asleep because the window was minimized or unfocused
    auto lastFrameTime = Clock::now();
    const auto loopStart = lastFrameTime;
    if (renderer && !player->hasRig() &&
        (testScene || debugModel || debugModelRef.valid() ||
         cameraEntity != entt::null)) { // a PlayerCamera replaces it
        flyCamera.emplace(testScene ? testScene->camera : debugCamera);
    }
    bool pointerCaptured = false; // by the fly camera while the right mouse button is held (not
                                  // with --relative-mouse, which keeps it)
    if (flyCamera) { // once per rendered frame, with the frame's input, before the extraction reads
                     // the camera entity (never inside a tick)
        world.addSystem(stok::Stage::Presentation, "fly_camera",
                        [&](stok::World &w, const stok::StageContext &context) {
                            flyCamera->update(input, context.dt, readFlyCameraSettings(cvars));
                            if (flyCamera->moved()) {
                                const stok::Camera camera = flyCamera->camera();
                                (testScene ? testScene->camera : debugCamera) = camera;
                                if (w.valid(cameraEntity)) {
                                    w.registry().get<stok::Transform>(cameraEntity) =
                                        stok::fromMatrix(glm::inverse(stok::cameraView(camera)));
                                }
                            }
                            if (window && !options.relativeMouse &&
                                flyCamera->looking() != pointerCaptured) {
                                pointerCaptured = flyCamera->looking();
                                window->setRelativeMouseMode(pointerCaptured);
                            }
                        });
    }
    if (window && player->hasRig() && !options.relativeMouse) { // mouse look needs the pointer; the
                                                                // menu (Task 9.6) will give it back
        window->setRelativeMouseMode(true);
    }
    const int64_t exitAfterReloads =
        std::get<int64_t>(cvars.info("asset.exit_after_reloads")->value);
    gameHotReload =
        std::get<bool>(cvars.info("game.hot_reload")->value) && gameHost && gameHost->module();
    // Task 8.5: data files; independent of the module's hot reload (the only contact is
    // suspend/resume around a module reload)
    if (typeRegistry && project) {
        dataFiles.emplace(*typeRegistry, vfs);
        dataFiles->setPollInterval(std::get<int64_t>(cvars.info("data.poll_ms")->value));
        stok::attachDataStore(world, &*dataFiles);
        dataFiles->scan();
        dataHotReload = std::get<bool>(cvars.info("data.hot_reload")->value);
    }
    // Task 11.6: particle effects; a test scene brings its own
    if (project && !testScene) {
        particleLibrary.emplace(vfs);
        particleLibrary->setPollInterval(std::get<int64_t>(cvars.info("data.poll_ms")->value));
        particleHotReload = std::get<bool>(cvars.info("data.hot_reload")->value);
    }
    const int64_t exitAfterDataReloads =
        std::get<int64_t>(cvars.info("data.exit_after_reloads")->value);
    const int64_t exitAfterModuleReloads =
        std::get<int64_t>(cvars.info("game.exit_after_reloads")->value);
    int64_t moduleReloadAttempts = 0;
    std::optional<Clock::time_point> dataReloadSeen;
    const auto reloadsDone = [&] {
        if (exitAfterModuleReloads > 0 && moduleReloadAttempts >= exitAfterModuleReloads) {
            return true;
        }
        if (exitAfterDataReloads > 0 && dataFiles &&
            dataFiles->reloadAttempts() >= exitAfterDataReloads) {
            // a test aid: stay a moment so that systems tick with the new data before the run ends
            if (!dataReloadSeen) {
                dataReloadSeen = Clock::now();
            }
            return Clock::now() - *dataReloadSeen > std::chrono::milliseconds(300);
        }
        if (exitAfterReloads == 0 || !assets) {
            return false;
        }
        const stok::AssetManagerStats assetStats = assets->stats();
        return assetStats.reloadedTotal + assetStats.reloadFailedTotal >= exitAfterReloads ||
               (watcher && watcher->stats().cookFailures >= exitAfterReloads);
    };
    while (!g_interrupted && !menu.quit && (!options.frames || renderedFrames < *options.frames) &&
           !reloadsDone()) {
        // A scripted run ignores the real devices (the script is the only input), a normal run
        // feeds them in.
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
            std::this_thread::sleep_for(
                std::chrono::milliseconds(intCVar("app.background_sleep_ms")));
            lastFrameTime = Clock::now(); // the time spent asleep is not game time
            continue;
        }

        const auto frameStart = Clock::now();
        const int64_t deltaNanoseconds =
            fixedDtNanoseconds > 0
                ? fixedDtNanoseconds
                : std::chrono::duration_cast<std::chrono::nanoseconds>(frameStart - lastFrameTime)
                      .count();
        lastFrameTime = frameStart;
        renderView.post.deltaSeconds =
            static_cast<float>(static_cast<double>(deltaNanoseconds) * 1e-9);
        renderView.particleDeltaSeconds = renderView.post.deltaSeconds;

        frameArena->reset(); // everything allocated from the arena last frame is gone now
        if (script) { // the scripted events of this frame happen before its ticks, in file order
            for (const stok::ScriptedEvent &scripted : script->eventsFor(renderedFrames)) {
                input.apply(scripted.event);
            }
        }
        menu.rebindEndedThisFrame = false;
        if (actionMap &&
            !menu.rebindAction.empty()) { // the next key or mouse button of the settings menu's
                                          // "press a key"; Escape cancels
            std::optional<stok::ActionBinding> picked;
            bool cancel = input.pressed(stok::Key::Escape);
            for (int i = 0; i < stok::KEY_COUNT && !cancel && !picked; ++i) {
                if (input.pressed(static_cast<stok::Key>(i))) {
                    picked = stok::ActionBinding{.kind = stok::ActionBinding::Kind::Key,
                                                 .key = static_cast<stok::Key>(i)};
                }
            }
            for (const stok::MouseButton button :
                 {stok::MouseButton::Left, stok::MouseButton::Right, stok::MouseButton::Middle}) {
                if (!cancel && !picked && input.pressed(button)) {
                    picked = stok::ActionBinding{.kind = stok::ActionBinding::Kind::MouseButton,
                                                 .mouseButton = button};
                }
            }
            if (picked || cancel) {
                std::string rebindError;
                if (picked && actionMap->rebindButton(menu.rebindAction, *picked, &rebindError)) {
                    ++menu.rebinds;
                } else if (picked) {
                    STOK_LOG_WARN(Player, "cannot rebind: {}", rebindError);
                }
                menu.rebindAction.clear();
                menu.rebindEndedThisFrame = true;
            }
        }
        if (actionState) { // the actions of this frame, from the input the scripted events just
                           // changed
            actionState->update(input);
            player->setSettings(stok::readPlayerSettings(cvars));
        }
        audio->setVolumes(stok::readAudioVolumes(cvars));
        audio->setEffects(stok::readAudioEffects(cvars));
        if (renderSettingsDirty) { // Task 11.11: the graphics settings that need no new GPU objects
                                   // apply at once
            renderSettingsDirty = false;
            auto flag = [&](const char *name) { return std::get<bool>(cvars.info(name)->value); };
            renderView.taa = flag("render.taa");
            renderView.fx.dof = flag("render.dof");
            renderView.fx.motionBlur = flag("render.motion_blur");
            renderView.fx.dofSamples = static_cast<uint32_t>(std::clamp<int64_t>(
                std::get<int64_t>(cvars.info("render.dof.samples")->value), 8, 64));
            renderView.fx.motionBlurSamples = static_cast<uint32_t>(std::clamp<int64_t>(
                std::get<int64_t>(cvars.info("render.motion_blur.samples")->value), 4, 64));
            renderView.gtao = flag("render.gtao");
            renderView.ssr = flag("render.ssr");
            renderView.fog = flag("render.fog");
            renderView.reflectionProbes = flag("render.reflection_probes");
            renderView.lightmaps = flag("render.lightmaps");
            renderView.decals = flag("render.decals");
            renderView.particles = flag("render.particles");
            renderView.clustered = flag("render.clustered");
            renderView.renderScale =
                static_cast<float>(std::get<double>(cvars.info("render.scale")->value));
            renderView.post.bloomStrength =
                static_cast<float>(std::get<double>(cvars.info("render.bloom.strength")->value));
            renderView.shadow.pcfRadius =
                static_cast<int>(std::get<int64_t>(cvars.info("render.shadow.pcf")->value));
            renderView.shadow.atlasBudget = static_cast<int>(
                std::get<int64_t>(cvars.info("render.shadow.atlas_budget")->value));
        }
        stok::FrameStep step = clock.advance(deltaNanoseconds);
        if (menu.paused) {
            step.ticks = 0; // a menu is open: the simulation waits, Presentation systems (the menu
                            // itself) still run
        }
        if (gameHotReload && typeRegistry &&
            gameHost->changed()) { // between frames, before any stage runs
            std::string reloadError;
            if (gameplay) {
                gameplay->clearCallbacks(); // timers and handlers are code of the module that is
                                            // about to go away
            }
            if (dataFiles) {
                dataFiles->suspend(); // the module's data structs go away with it
            }
            gameHost->reload(*typeRegistry, world, &reloadError);
            if (dataFiles) {
                dataFiles->resume(); // success or not: whatever struct is registered now reads its
                                     // files again
            }
            ++moduleReloadAttempts;
        }
        if (dataHotReload && dataFiles) {
            dataFiles->poll();
        }
        if (particleLibrary && (particleLibrary->version() == 0 || particleHotReload) &&
            particleLibrary->poll(
                particleLibrary->version() ==
                0)) { // the first look is at once, later ones only with data.hot_reload
            std::vector<stok::ParticleEffect> table;
            std::vector<std::string> names;
            for (const stok::ParticleLibrary::Effect &effect : particleLibrary->effects()) {
                const stok::ParticleEffectData &d = effect.data;
                stok::ParticleEffect e;
                e.name = effect.name;
                e.additive = d.additive;
                e.rate = d.rate;
                e.burst = static_cast<uint32_t>(std::max(d.burst, 0));
                e.lifetime[0] = d.lifetimeMin;
                e.lifetime[1] = std::max(d.lifetimeMin, d.lifetimeMax);
                e.speed[0] = d.speedMin;
                e.speed[1] = d.speedMax;
                e.coneAngle = d.coneAngle;
                e.radius = d.radius;
                e.size[0] = d.sizeStart;
                e.size[1] = d.sizeEnd;
                std::memcpy(e.color0, &d.color0[0], sizeof(e.color0));
                std::memcpy(e.color1, &d.color1[0], sizeof(e.color1));
                std::memcpy(e.gravity, &d.gravity[0], sizeof(e.gravity));
                e.drag = d.drag;
                e.softness = d.softness;
                e.spin = d.spin;
                e.stretch = d.stretch;
                table.push_back(e);
                names.push_back(effect.name);
            }
            if (renderer) {
                renderer->setParticleEffects(table);
            }
            if (sceneRuntime) {
                sceneRuntime->setParticleEffectNames(std::move(names));
            }
        }
        {
            STOK_PROFILE_ZONE("frame");
            for (int tick = 0; tick < step.ticks; ++tick) {
                STOK_PROFILE_ZONE("tick");
                // Only the first tick after an edge sees it (later ticks of the frame see none),
                // and an edge that happens in a frame without a tick waits for the next frame's
                // first tick.
                const stok::TickInput edges = input.consumeForTick();
                if (inputTrace) {
                    inputTrace->recordTick(edges);
                }
                player->setTickInput(edges);
                world.runFixedTick(clock.tickSeconds()); // PreSimulation, Physics, PostSimulation
            }
            if (sceneRuntime) {
                sceneRuntime->setAspect(static_cast<float>(renderer->width()) /
                                        static_cast<float>(renderer->height()));
            }
            world.runFrame(static_cast<double>(deltaNanoseconds) * 1e-9,
                           step.alpha); // Presentation (fly camera), Extraction (render list)
            if (gameplay) { // decision 121: a level switch asked for by the game runs here, between frames
                const stok::game::LevelLoader levelLoader{
                    .exists = [&](const std::string &path) { return vfs.exists(path); },
                    .load = [&](const std::string &path) {
                        if (sceneLightmaps) { // belonged to the old level
                            sceneLightmaps.reset();
                            if (assets) {
                                assets->setLightmapUvs(false);
                            }
                        }
                        if (!loadSceneFile(path)) {
                            return false;
                        }
                        stok::updateTransforms(world);
                        if (sceneRuntime) {
                            sceneRuntime->resolveModels();
                        }
                        cameraEntity = entt::null;
                        cameraIsRuntimeOnly = false;
                        for (auto [entity, camera] : world.registry().view<stok::CameraComponent>().each()) {
                            if (camera.active) {
                                cameraEntity = entity;
                                break;
                            }
                        }
                        return true;
                    }};
                if (stok::game::applyLevelRequest(world, levelLoader) && sceneRuntime) {
                    sceneRuntime->buildRenderList(step.alpha); // the list made before the switch holds meshes of destroyed entities
                }
            }
            if (!audio->hasDevice()) {
                audio->renderOffline(
                    static_cast<double>(deltaNanoseconds) *
                    1e-9); // headless or dumping: the stream follows the frame clock
            }
            if (assets) {
                if (watcher) {
                    watcher->poll(*assets);
                }
                assets->update(); // GPU uploads of what the load jobs finished, within
                                  // asset.upload_budget_kb
            }
            {
                STOK_PROFILE_ZONE("present");
                if (renderer && !testMeshes.empty()) {
                    stok::makeTestCubeViewProjection(static_cast<float>(renderer->width()) /
                                                         static_cast<float>(renderer->height()),
                                                     renderView.list.camera.viewProjection);
                    renderView.list.draws = testMeshes;
                    renderView.list.lights = std::span<const stok::RenderLight>(&defaultSun, 1);
                }
                if (renderer && sceneRuntime) {
                    renderView.list = sceneRuntime->renderList();
                    updateGrading(); // Task 13.2a: the cvars, then the post volumes around the camera
                    if (sceneLightmaps) {
                        renderView.lightmapTextures = sceneLightmaps->textures();
                    }
                    renderView.probeBakeAllowed =
                        !(assets &&
                          assets->busy()); // Task 11.8a: bake once the scene's assets are in
                    if (renderView.list.lights.empty()) { // no light entities yet (Task 5.3): the
                                                          // player's default sun
                        renderView.list.lights = std::span<const stok::RenderLight>(&defaultSun, 1);
                    }
                } else if (renderer && debugModel) { // render.model_materials=false: the palette
                                                     // model, no entities
                    const glm::mat4 viewProjection = stok::cameraViewProjection(
                        debugCamera, static_cast<float>(renderer->width()) /
                                         static_cast<float>(renderer->height()));
                    std::memcpy(renderView.list.camera.viewProjection, &viewProjection[0][0],
                                sizeof(renderView.list.camera.viewProjection));
                    std::copy(&debugCamera.position[0], &debugCamera.position[0] + 3,
                              renderView.list.camera.position);
                    renderView.list.draws = debugModel->draws;
                    renderView.list.lights = std::span<const stok::RenderLight>(&defaultSun, 1);
                }
                if (renderer && debugTextureRef.valid()) {
                    debugQuad.texture = debugTextureRef.gpu();
                    renderView.quads = std::span<const stok::QuadDraw>(&debugQuad, 1);
                }
                if (renderer && testScene) {
                    const float aspect = static_cast<float>(renderer->width()) /
                                         static_cast<float>(renderer->height());
                    const glm::mat4 viewProjection =
                        stok::cameraViewProjection(testScene->camera, aspect);
                    std::memcpy(renderView.list.camera.viewProjection, &viewProjection[0][0],
                                sizeof(renderView.list.camera.viewProjection));
                    // Task 11.1: the motion vectors need last frame's camera; a scene may fix it
                    // (`motion`), otherwise the fly camera's last frame counts
                    const glm::mat4 previousViewProjection =
                        testScene->previousCamera
                            ? stok::cameraViewProjection(*testScene->previousCamera, aspect)
                            : (testSceneFrames > 0 ? testScenePrevious : viewProjection);
                    std::memcpy(renderView.list.camera.previousViewProjection,
                                &previousViewProjection[0][0],
                                sizeof(renderView.list.camera.previousViewProjection));
                    testScenePrevious = viewProjection;
                    ++testSceneFrames;
                    std::copy(&testScene->camera.position[0], &testScene->camera.position[0] + 3,
                              renderView.list.camera.position);
                    renderView.list.camera.nearPlane = testScene->camera.nearPlane; // Task 13.2b
                    renderView.list.camera.farPlane = testScene->camera.farPlane;
                    renderView.list.camera.fovY = testScene->camera.fovY;
                    renderView.list.camera.focusDistance = testScene->focusDistance;
                    renderView.list.camera.focalLength = testScene->focalLength;
                    renderView.list.camera.aperture = testScene->aperture;
                    renderView.list.draws = testScene->draws;
                    renderView.list.decals = testScene->decals;
                    renderView.list.particles = testScene->particles;
                    renderView.list.reflectionProbes = testScene->reflectionProbes;
                    renderView.list.fogVolumes = testScene->fogVolumes;
                    renderView.list.owner = testScene->owner;
                    {
                        stok::Camera viewModelCamera = testScene->camera;
                        if (testScene->viewModelFovY > 0.0f) {
                            viewModelCamera.fovY = testScene->viewModelFovY;
                        }
                        const glm::mat4 viewModelProjection = stok::cameraViewProjection(
                            viewModelCamera, static_cast<float>(renderer->width()) /
                                                 static_cast<float>(renderer->height()));
                        std::memcpy(renderView.list.viewModel.viewProjection,
                                    &viewModelProjection[0][0],
                                    sizeof(renderView.list.viewModel.viewProjection));
                        std::memcpy(renderView.list.viewModel.previousViewProjection,
                                    &viewModelProjection[0][0],
                                    sizeof(renderView.list.viewModel.viewProjection));
                    }
                    renderView.quads = testScene->quads;
                    renderView.list.lights =
                        testScene->ownLighting
                            ? std::span<const stok::RenderLight>(testScene->lights)
                            : std::span<const stok::RenderLight>(&defaultSun, 1);
                }
                if (renderer) {
                    const float *sceneAmbient =
                        testScene && testScene->ownLighting ? testScene->ambient : ambient;
                    std::copy(sceneAmbient, sceneAmbient + 3, renderView.list.ambient);
                }
                if (ui) {
                    const stok::WindowState &uiWindow = window->state();
                    const float pointerScale = uiWindow.width > 0
                                                   ? static_cast<float>(renderer->width()) /
                                                         static_cast<float>(uiWindow.width)
                                                   : 1.0f;
                    ui->update(&input, pointerScale, static_cast<double>(deltaNanoseconds) * 1e-9);
                    renderView.uiLayer = &ui->layer();
                }
                if (renderer) { // with --screenshot every frame is copied out, so the last one is
                                // what ends up in the file
                    renderer->renderFrame(renderView, options.screenshot.has_value());
                }
                // presentation goes here, drawing with step.alpha (Phase 2): animation, camera
                // (reads the mouse motion once per frame, never inside a tick), render
            }
        }
        if (inputTrace) {
            inputTrace->recordFrame(renderedFrames, input);
        }
        input.endFrame(); // pressed/released and the mouse motion belong to this frame only
        STOK_PROFILE_FRAME();
        const double frameMs =
            std::chrono::duration<double, std::milli>(Clock::now() - frameStart).count();
        stats.addFrame(frameMs);
        {
            STOK_PROFILE_ZONE("perf record");
            stok::PerfRecorder::Sample sample;
            sample.cpuMs = frameMs;
            if (gpu) { // the newest frame the GPU has finished (up to 2 frames old)
                for (const stok::GpuPassTime &pass : gpu->passTimes()) {
                    sample.passes.push_back({pass.name, pass.lastMs});
                    sample.gpuMs += pass.lastMs;
                }
            }
            if (renderer) {
                sample.draws = renderer->drawCallsTotal() - perfDrawCalls;
                sample.triangles = renderer->trianglesDrawnTotal() - perfTriangles;
                perfDrawCalls = renderer->drawCallsTotal();
                perfTriangles = renderer->trianglesDrawnTotal();
            }
            perf.addFrame(std::move(sample));
        }
        ++renderedFrames;
        if (renderedFrames == 1) { // the first frame is out: now the window may appear
            const double startupMs =
                std::chrono::duration<double, std::milli>(Clock::now() - startupBegin).count();
            stats.setRunValue("player.startup_ms", startupMs);
            STOK_LOG_INFO(Player, "startup took {:.0f} ms", startupMs);
            if (presenting && !options.headless) {
                window->show();
            }
        }
        if (benchmark && renderedFrames == benchmark->warmup) {
            perf.clear(); // the results cover the frames after the warmup
        }

        // Task 10.10: render.max_fps holds a real-time run to a frame period. The deadline moves by
        // whole periods (no drift); after a long frame it restarts from now instead of racing to
        // catch up. Sleep until 1.5 ms before the deadline (Windows sleeps are coarse), spin the
        // rest.
        const double maxFps = std::get<double>(cvars.info("render.max_fps")->value);
        const bool limited = fixedDtNanoseconds == 0 && maxFps > 0.0;
        if (limited) {
            const auto period = std::chrono::nanoseconds(static_cast<int64_t>(1e9 / maxFps));
            const auto now = std::chrono::steady_clock::now();
            frameDeadline += period;
            if (frameDeadline < now) {
                frameDeadline = now;
            } else {
                STOK_PROFILE_ZONE("frame limiter");
                if (frameDeadline - now > std::chrono::microseconds(1500)) {
                    std::this_thread::sleep_until(frameDeadline - std::chrono::microseconds(1500));
                }
                while (std::chrono::steady_clock::now() < frameDeadline) {
                    std::this_thread::yield();
                }
            }
            const auto released = std::chrono::steady_clock::now();
            limiterIntervalsUs.push_back(
                std::chrono::duration<double, std::micro>(released - lastRelease).count());
            lastRelease = released;
        }
        // A run that does not present has no vsync to wait for, so do not spin a whole core; a
        // fixed-dt run goes as fast as it can.
        if (fixedDtNanoseconds == 0 && !presenting &&
            !limited) { // a presenting run is paced by the present mode (vsync with fifo)
            if (const int64_t sleepMs = intCVar("app.frame_sleep_ms"); sleepMs > 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(sleepMs));
            }
        }
    }

    // For checking the timing by hand: in a real-time run the simulated time must follow the wall
    // clock of the loop (it lags by the last frame's sleep), and ticks must be exactly
    // floor(simulated seconds x tick rate).
    const int64_t loopWallNanoseconds =
        std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - loopStart).count();
    const stok::FrameClock::Totals &simulated = clock.totals();
    perf.publishStats(stats);
    if (benchmark) {
        std::string benchError;
        const fs::path benchOut =
            options.benchOut ? *options.benchOut : fs::path("bench_" + benchmark->name + ".json");
        if (!stok::writeBenchmarkResult(
                benchOut, *benchmark, perf, gpu ? gpu->info().name : std::string(),
                renderer ? renderer->width() : 0, renderer ? renderer->height() : 0, &benchError)) {
            STOK_LOG_ERROR(Player, "cannot write the benchmark result: {}", benchError);
            return finish(EXIT_RUNTIME_FAILURE);
        }
        std::printf("benchmark %s: %lld frames, cpu p50 %.3f ms, gpu p50 %.3f ms -> %s\n",
                    benchmark->name.c_str(), static_cast<long long>(perf.size()), perf.cpu().p50,
                    perf.gpu().p50, benchOut.string().c_str());
    }
    if (limiterIntervalsUs.size() > 2) { // Task 10.10: the first interval includes the start-up
        limiterIntervalsUs.erase(limiterIntervalsUs.begin());
        std::sort(limiterIntervalsUs.begin(), limiterIntervalsUs.end());
        const auto at = [&](double q) {
            return static_cast<int64_t>(limiterIntervalsUs[static_cast<size_t>(
                q * static_cast<double>(limiterIntervalsUs.size() - 1))]);
        };
        stats.setCounter("render.limiter.p50Us", at(0.5));
        stats.setCounter("render.limiter.p95Us", at(0.95));
        stats.setCounter("render.limiter.maxUs", at(1.0));
    }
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
        const int64_t unplayed =
            std::count_if(script->events().begin(), script->events().end(),
                          [&](const stok::ScriptedEvent &e) { return e.frame >= renderedFrames; });
        stats.setCounter("input.scriptEventsUnplayed", unplayed);
        if (unplayed > 0) {
            STOK_LOG_WARN(
                Player,
                "{} scripted input event(s) were never played: the run ended after {} frame(s)",
                unplayed, renderedFrames);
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
        if (!shotPath || !renderer->readLastCapture(&picture, &error) ||
            !stok::writePng(*shotPath, picture, &error)) {
            STOK_LOG_ERROR(Player, "cannot save the screenshot: {}", error);
            return finish(EXIT_RUNTIME_FAILURE);
        }
        STOK_LOG_INFO(Player, "screenshot {}x{} saved to {}", picture.width, picture.height,
                      shotPath->string());
    }
    std::printf("stok_player: ran %lld frame(s), %lld tick(s) at %d Hz\n",
                static_cast<long long>(renderedFrames), static_cast<long long>(simulated.ticks),
                clock.tickRate());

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
