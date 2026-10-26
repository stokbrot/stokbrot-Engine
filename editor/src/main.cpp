#include "auto_cooker.hpp"
#include "command_line.hpp"
#include "console_panel.hpp"
#include "editor_camera.hpp"
#include "editor_scene.hpp"
#include "editor_shell.hpp"
#include "exit_codes.hpp"
#include "project_browser.hpp"
#include "perf_panel.hpp"
#include "project_settings.hpp"
#include "project_templates.hpp"

#include "stok/core/crash.hpp"
#include "stok/core/cvar.hpp"
#include "stok/core/frame_stats.hpp"
#include "stok/core/image.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/project.hpp"
#include "stok/core/version.hpp"
#include "stok/core/vfs.hpp"
#include "stok/game/game_module.hpp"
#include "stok/gpu/gpu_device.hpp"
#include "stok/platform/input.hpp"
#include "stok/platform/input_script.hpp"
#include "stok/platform/window.hpp"
#include "stok/render/camera.hpp"
#include "stok/render/renderer.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <variant>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

STOK_DEFINE_LOG_CATEGORY(Editor, "editor")

namespace {

namespace fs = std::filesystem;

constexpr const char *LAYOUT_FILE = "user://editor_layout.ini";
constexpr const char *RECENT_FILE = "user://recent_projects.txt";

// Folder of the running executable; engine_assets/ and templates/ are copied next to it by the build.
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

std::optional<std::string> environmentVariable(const char *name) {
    std::optional<std::string> value;
#if defined(_WIN32)
    char *text = nullptr;
    size_t length = 0;
    if (_dupenv_s(&text, &length, name) == 0 && text != nullptr) {
        value = text;
    }
    std::free(text);
#else
    if (const char *text = std::getenv(name)) {
        value = text;
    }
#endif
    return value;
}

// %APPDATA%/Stokbrot/editor: the editor's own settings (window layout, recent projects).
fs::path defaultUserDirectory() { return fs::path(environmentVariable("APPDATA").value_or(fs::temp_directory_path().string())) / "Stokbrot" / "editor"; }

// Where the project browser puts a new project unless told otherwise: Documents/Stokbrot Projects.
fs::path defaultProjectsDirectory() {
    const fs::path home = environmentVariable("USERPROFILE").value_or(environmentVariable("HOME").value_or("."));
    return home / "Documents" / "Stokbrot Projects";
}

// --list-templates and --new-project: no window, no GPU.
int runTemplateJob(const stok::editor::CommandLine &options, const char *argv0) {
    using namespace stok::editor;
    const fs::path root = options.templatesDir ? *options.templatesDir : executableDirectory(argv0) / "templates";
    const std::vector<TemplateInfo> templates = listTemplates(root);
    if (options.listTemplates) {
        for (const TemplateInfo &info : templates) {
            std::printf("%s\t%s\t%s\n", info.id.c_str(), info.name.c_str(), info.description.c_str());
        }
        if (!options.newProject) {
            return templates.empty() ? EXIT_INPUT_FILE : EXIT_OK;
        }
    }
    const auto found = std::find_if(templates.begin(), templates.end(), [&](const TemplateInfo &info) { return info.id == options.templateId; });
    if (found == templates.end()) {
        std::fprintf(stderr, "stok_editor: no template '%s' in %s\n", options.templateId.c_str(), root.string().c_str());
        return EXIT_INPUT_FILE;
    }
    const CreateProjectResult created = createProjectFromTemplate(*found, options.directory.value_or(fs::current_path()), *options.newProject);
    if (!created.projectFile) {
        std::fprintf(stderr, "stok_editor: cannot create the project: %s\n", created.error.c_str());
        return created.badArguments ? EXIT_USAGE : EXIT_RUNTIME_FAILURE;
    }
    std::printf("%s\n", created.projectFile->string().c_str());
    return EXIT_OK;
}

// Task 6.2: the editor camera's tunables (rule 9: tunables are cvars)
void registerEditorCameraCVars(stok::CVarRegistry &registry) {
    if (registry.exists("editor.camera.fly_speed")) {
        return;
    }
    const auto range = [](double low, double high) {
        return [low, high](const stok::CVarValue &value) -> std::string {
            const double v = std::get<double>(value);
            return (v >= low && v <= high) ? std::string() : "must be between " + std::to_string(low) + " and " + std::to_string(high);
        };
    };
    registry.add<double>("editor.camera.fly_speed", 4.0, "Viewport camera fly speed in metres per second (Task 6.2; LeftShift is 4x, the wheel scales it)",
                         stok::CVAR_NONE, range(0.01, 1000.0));
    registry.add<bool>("editor.auto_cook", true, "Cook the project's assets in the background when a project opens and when files in assets/ change (Task 12.1, decision 099)",
                       stok::CVAR_NONE);
    registry.add<double>("editor.camera.look_sensitivity", 0.003, "Viewport camera mouse look in radians per raw mouse count (Task 6.2)", stok::CVAR_NONE,
                         range(0.00001, 0.1));
}

} // namespace

int main(int argc, char **argv) {
    using namespace stok::editor;

    const ParseResult parsed = parseCommandLine(argc, argv);
    if (!parsed.error.empty()) {
        std::fprintf(stderr, "stok_editor: %s\ntry: stok_editor --help\n", parsed.error.c_str());
        return EXIT_USAGE;
    }
    const CommandLine &options = parsed.options;
    if (options.help) {
        std::fputs(usageText(), stdout);
        std::fflush(stdout);
        return EXIT_OK;
    }
    if (options.listTemplates || options.newProject) {
        const int code = runTemplateJob(options, argv[0]);
        stok::logFlush();
        return code;
    }

    stok::installCrashHandler();
    std::printf("stok_editor: Stokbrot Engine %s\n", stok::engineVersion());

    stok::FrameStats stats;
    stats.setRunValue("headless", options.headless);
    stats.setRunValue("tracy", stok::PROFILER_ENABLED);

    stok::CVarRegistry &cvars = stok::CVarRegistry::global();
    stok::registerCoreCVars(cvars);
    stok::registerGpuCVars(cvars);
    stok::registerRenderCVars(cvars);
    registerEditorCameraCVars(cvars);

    stok::Vfs vfs;
    std::unique_ptr<stok::Window> window;
    std::unique_ptr<stok::GpuDevice> gpu;
    std::unique_ptr<stok::Renderer> renderer; // destroyed before the device
    std::unique_ptr<EditorScene> scene; // the open project's start scene; destroyed before the renderer
    std::unique_ptr<stok::GameModule> gameModule; // Task 8.2: the open project's module; one per process, a library is never unloaded
    EditorCamera editorCamera;
    stok::RenderLight defaultSun = {.type = stok::LightType::Directional, .direction = {0.35f, -0.55f, -0.75f}, .intensity = 3.0f}; // a scene with no light
    const fs::path userDir = options.userDir ? *options.userDir : defaultUserDirectory();
    EditorShell shell;
    ProjectBrowser browser;
    std::optional<stok::Project> project;
    ConsolePanel console(cvars, options.headless ? stok::LogLevel::Warn : stok::LogLevel::Info);
    ProjectSettings projectSettings;
    // Task 10.0: the Performance panel; the player and the benchmarks sit next to the editor
    std::optional<AutoCooker> autoCooker; // Task 12.1: cooks the open project's assets in the background (declared after the scene: stops first)
    int64_t cookRunsSeen = 0;
    std::string saveNotice; // File > Save Scene: shown in the status bar for a few seconds
    bool saveNoticeIsError = false;
    bool sceneDirtyShown = false; // whether the project name shows the unsaved-changes star
    std::chrono::steady_clock::time_point saveNoticeTime;
    PerfPanel perfPanel(executableDirectory(argv[0]) / "stok_player.exe", executableDirectory(argv[0]) / "engine_assets" / "bench", userDir / "perf");
    int64_t perfDrawCalls = 0;
    int64_t perfTriangles = 0;
    std::vector<fs::path> recentProjects;
    int64_t projectsOpened = 0;
    int64_t projectsCreated = 0;
    int64_t projectsClosed = 0;
    int64_t openFailures = 0;

    const auto finish = [&](int exitCode) {
        stats.setRunValue("exitCode", static_cast<int64_t>(exitCode));
        stats.setCounter("editor.projects.opened", projectsOpened);
        stats.setCounter("editor.projects.created", projectsCreated);
        stats.setCounter("editor.projects.closed", projectsClosed);
        stats.setCounter("editor.projects.open_failures", openFailures);
        shell.publishStats(stats);
        perfPanel.publishStats(stats);
        if (autoCooker) {
            autoCooker->publishStats(stats);
        }
        browser.publishStats(stats);
        editorCamera.publishStats(stats);
        console.publishStats(stats);
        projectSettings.publishStats(stats);
        if (gameModule) {
            gameModule->publishStats(stats);
        }
        stok::publishGameModuleStats(stats);
        if (scene) {
            scene->publishStats(stats);
        }
        autoCooker.reset();
        scene.reset(); // the scene's meshes are GPU objects: free them before the renderer
        if (renderer) {
            renderer->reportStats(stats);
        }
        if (gpu) {
            gpu->reportStats(stats);
            renderer.reset();
            gpu.reset(); // destroy first: leak reports from vkDestroyDevice must be counted too
        }
        stats.setCounter("gpu.leaks", stok::gpuLeakedResources());
        const stok::GpuValidationCounts validation = stok::gpuValidationCounts();
        stats.setCounter("gpu.validation.errors", validation.errors);
        stats.setCounter("gpu.validation.warnings", validation.warnings);
        const stok::LogCounts logged = stok::logCounts();
        stats.setCounter("log.warnings", logged.warnings);
        stats.setCounter("log.errors", logged.errors);
        stats.setCounter("log.critical", logged.critical);
        const stok::VfsStats files = vfs.stats();
        stats.setCounter("vfs.reads", files.reads);
        stats.setCounter("vfs.writes", files.writes);
        stok::logFlush();
        std::fflush(stdout);
        if (options.stats) {
            std::string error;
            if (!stats.writeJson(*options.stats, &error)) {
                STOK_LOG_ERROR(Editor, "cannot write stats: {}", error);
                return exitCode == EXIT_OK ? static_cast<int>(EXIT_RUNTIME_FAILURE) : exitCode;
            }
        }
        return exitCode;
    };

    {
        std::string error;
        if (!vfs.mountFolder("engine", executableDirectory(argv[0]) / "engine_assets", 0, false, &error) ||
            !vfs.mountFolder("user", userDir, 0, true, &error) || !vfs.mountFolder("cache", userDir / "cache", 0, true, &error)) {
            STOK_LOG_WARN(Editor, "{}", error);
        }
    }

    // Task 6.8: the Console panel (log, cvars, stats) and the Project Settings window belong to the editor, not to a project
    console.setStatsSource([&](stok::FrameStats &live) {
        shell.publishStats(live);
        editorCamera.publishStats(live);
        console.publishStats(live);
        perfPanel.publishStats(live);
        if (scene) {
            scene->publishStats(live);
        }
        if (renderer) {
            renderer->reportStats(live);
        }
    });
    shell.setPanelContent("Console", [&] { console.draw(); });
    shell.setPanelContent("Performance", [&] { perfPanel.draw(project ? project->rootDirectory() : fs::path()); });
    if (options.perfPanel) {
        shell.openPanel("Performance");
    }
    shell.setOverlay([&] { projectSettings.draw(project ? &*project : nullptr); });

    // The viewport's scene: the project's start scene in a world of its own, seen from the scene's camera until the editor camera moves.
    const auto startScene = [&] {
        shell.setEditMenu(nullptr);
        shell.setSaveHandler(nullptr);
        shell.setPanelContent("Assets", nullptr);
        shell.setPanelContent("Viewport", nullptr);
        shell.setPanelContent("Hierarchy", nullptr); // the panels hold the scene: let go before it is destroyed
        shell.setPanelContent("Inspector", nullptr);
        scene.reset();
        if (!renderer || !project) {
            return;
        }
        scene = std::make_unique<EditorScene>(*renderer, vfs);
        std::string error;
        // the project's game module: its components must be known before the scene file is read. A module that is missing or does not match is
        // a logged error; the project opens without it.
        const fs::path moduleFile = stok::findGameModuleFile(*project, {executableDirectory(argv[0])});
        if (!moduleFile.empty()) {
            if (!gameModule || gameModule->path() != moduleFile) {
                gameModule = stok::GameModule::open(moduleFile, &error);
            }
            if (gameModule && !scene->useGameModule(*gameModule, &error)) {
                STOK_LOG_ERROR(Editor, "game module: {}", error);
            }
        }
        const fs::path file = project->rootDirectory() / project->startScene();
        if (!scene->load(file, &error)) {
            STOK_LOG_WARN(Editor, "cannot show the start scene: {}", error);
        }
        shell.setEditMenu([&] { scene->panels().drawEditMenu(); });
        shell.setSaveHandler([&] {
            std::string saveError;
            if (scene->save(project->rootDirectory() / project->startScene(), &saveError)) {
                saveNotice = "Saved " + project->startScene();
                saveNoticeIsError = false;
            } else {
                saveNotice = "Save failed: " + saveError;
                saveNoticeIsError = true;
                STOK_LOG_ERROR(Editor, "save scene: {}", saveError);
            }
            saveNoticeTime = std::chrono::steady_clock::now();
        });
        shell.setPanelContent("Viewport", [&] { scene->tools().draw(); });
        shell.setPanelContent("Assets", [&] { scene->assetBrowser().draw(); });
        shell.setPanelContent("Hierarchy", [&] { scene->panels().drawHierarchy(); });
        shell.setPanelContent("Inspector", [&] { scene->panels().drawInspector(); });
        const std::optional<stok::Camera> &pose = scene->sceneCamera();
        editorCamera.reset(pose ? pose->position : glm::vec3(0.0f, 3.0f, 8.0f), pose ? pose->target : glm::vec3(0.0f));
    };

    // Opens a project: mounts project:// (replacing the previous project's mount), names the window and moves the project to the top of the
    // recent list. On failure nothing changes and the message says why.
    const auto openProject = [&](const fs::path &fileOrFolder, std::string *error) {
        stok::ProjectLoadResult loaded = stok::Project::load(fileOrFolder);
        if (!loaded.project) {
            *error = loaded.error;
            ++openFailures;
            return false;
        }
        autoCooker.reset();
        shell.setStatusProvider(nullptr);
        if (project) {
            vfs.unmountFolder("project", project->rootDirectory());
            vfs.unmountFolder("cache", project->rootDirectory() / ".cache");
        } else {
            vfs.unmountFolder("cache", userDir / "cache");
        }
        project = std::move(loaded.project);
        if (!vfs.mountFolder("project", project->rootDirectory(), 0, false, error)) {
            STOK_LOG_WARN(Editor, "{}", *error);
        }
        // the cooked assets of a project live in its .cache, where stok_cooker and the player put and look for them (Task 6.6)
        std::error_code cacheError;
        fs::create_directories(project->rootDirectory() / ".cache", cacheError);
        std::string cacheMountError;
        if (!vfs.mountFolder("cache", project->rootDirectory() / ".cache", 0, true, &cacheMountError)) {
            STOK_LOG_WARN(Editor, "{}", cacheMountError);
        }
        // Task 12.1 (decision 099): cook what is not cooked yet, in the background; the status bar and the Assets panel show how it goes
        if (std::get<bool>(cvars.info("editor.auto_cook")->value)) {
            const fs::path cookerExe = executableDirectory(argv[0]) / "stok_cooker.exe";
            AutoCooker::Config cookConfig{.cookerExe = cookerExe, .projectFolder = project->rootDirectory()};
            { // tests: a slow cook of a small project
                char *delay = nullptr;
                size_t delayLength = 0;
                if (_dupenv_s(&delay, &delayLength, "STOK_TEST_COOK_DELAY_MS") == 0 && delay != nullptr) {
                    cookConfig.testDelayMs = static_cast<uint32_t>(std::strtoul(delay, nullptr, 10));
                    std::free(delay);
                }
            }
            autoCooker.emplace(std::move(cookConfig));
            cookRunsSeen = 0;
        }
        saveNotice.clear();
        shell.setStatusProvider([&]() -> std::pair<std::string, bool> {
            if (!saveNotice.empty() && std::chrono::steady_clock::now() - saveNoticeTime < std::chrono::seconds(5)) {
                return {saveNotice, saveNoticeIsError};
            }
            if (!autoCooker) {
                return {};
            }
            const AutoCooker::Status status = autoCooker->status();
            if (status.running && !status.progress.empty()) {
                return {status.progress, false};
            }
            if (status.text.empty() && scene && scene->assetBrowser().pendingCook() != 0) {
                return {"Cooking " + std::to_string(scene->assetBrowser().pendingCook()) + " asset(s)...", false};
            }
            return {status.text, status.error};
        });
        shell.setProjectName(project->name());
        sceneDirtyShown = false;
        if (window) {
            window->setTitle("Stokbrot Editor - " + project->name());
        }
        rememberProject(&recentProjects, fs::absolute(project->projectFile()).lexically_normal());
        std::string writeError;
        if (!vfs.writeFile(RECENT_FILE, formatRecentProjects(recentProjects), &writeError)) {
            STOK_LOG_WARN(Editor, "cannot save the recent projects: {}", writeError);
        }
        browser.setRecent(recentProjects);
        ++projectsOpened;
        startScene();
        STOK_LOG_INFO(Editor, "opened project '{}' ({})", project->name(), project->projectFile().string());
        return true;
    };
    const auto closeProject = [&] {
        if (!project) {
            return;
        }
        projectSettings.close();
        shell.setEditMenu(nullptr);
        shell.setSaveHandler(nullptr);
        shell.setPanelContent("Assets", nullptr);
        shell.setPanelContent("Viewport", nullptr);
        shell.setPanelContent("Hierarchy", nullptr);
        shell.setPanelContent("Inspector", nullptr);
        scene.reset();
        autoCooker.reset();
        shell.setStatusProvider(nullptr);
        vfs.unmountFolder("project", project->rootDirectory());
        vfs.unmountFolder("cache", project->rootDirectory() / ".cache");
        std::string cacheMountError;
        if (!vfs.mountFolder("cache", userDir / "cache", 0, true, &cacheMountError)) {
            STOK_LOG_WARN(Editor, "{}", cacheMountError);
        }
        STOK_LOG_INFO(Editor, "closed project '{}'", project->name());
        project.reset();
        shell.setProjectName("");
        sceneDirtyShown = false;
        if (window) {
            window->setTitle("Stokbrot Editor");
        }
        ++projectsClosed;
    };

    {
        const std::optional<std::string> saved = vfs.exists(RECENT_FILE) ? vfs.readText(RECENT_FILE, nullptr) : std::nullopt;
        recentProjects = parseRecentProjects(saved.value_or(std::string()));
        browser.setRecent(recentProjects);
        browser.setTemplates(listTemplates(options.templatesDir ? *options.templatesDir : executableDirectory(argv[0]) / "templates"));
        browser.setDefaultParent(options.directory ? *options.directory : defaultProjectsDirectory());
    }
    if (options.project) {
        std::string error;
        if (!openProject(*options.project, &error)) {
            STOK_LOG_ERROR(Editor, "cannot open project: {}", error);
            return finish(EXIT_INPUT_FILE);
        }
        stats.setRunValue("project", project->name());
    }

    {
        std::string error;
        window = stok::Window::create({.title = project ? "Stokbrot Editor - " + project->name() : "Stokbrot Editor",
                                       .width = options.width,
                                       .height = options.height,
                                       .resizable = true,
                                       .headless = options.headless,
                                       .vulkan = !options.headless,
                                       .textInput = true},
                                      &error);
        if (!window) {
            STOK_LOG_ERROR(Editor, "{}", error);
            return finish(EXIT_RUNTIME_FAILURE);
        }
        stats.setRunValue("videoDriver", window->videoDriver());

        gpu = stok::GpuDevice::create({.appName = "Stokbrot Editor",
                                       .validation = std::get<bool>(cvars.info("gpu.validation")->value),
                                       .syncValidation = std::get<bool>(cvars.info("gpu.sync_validation")->value),
                                       .window = options.headless ? nullptr : window.get()},
                                      &error);
        if (!gpu) {
            STOK_LOG_ERROR(Editor, "cannot create the GPU device: {}", error);
            return finish(EXIT_RUNTIME_FAILURE);
        }
        stats.setRunValue("gpu.device", gpu->info().name);

        // the target has the size of the window in pixels; the window resizing does not resize it yet (Task 6.2 gives the viewport its own target)
        const stok::WindowState &size = window->state();
        renderer = stok::Renderer::create(
            *gpu,
            {.width = static_cast<uint32_t>(size.pixelWidth > 0 ? size.pixelWidth : options.width),
             .height = static_cast<uint32_t>(size.pixelHeight > 0 ? size.pixelHeight : options.height),
             .vfs = &vfs,
             .ui = true},
            &error);
        if (!renderer) {
            STOK_LOG_ERROR(Editor, "cannot create the renderer: {}", error);
            return finish(EXIT_RUNTIME_FAILURE);
        }
    }
    startScene(); // a project given on the command line was opened before there was a renderer

    {
        const std::optional<std::string> saved = vfs.exists(LAYOUT_FILE) ? vfs.readText(LAYOUT_FILE, nullptr) : std::nullopt;
        shell.init(saved.value_or(std::string()), options.resetLayout);
    }

    stok::InputState input;
    stok::RenderView view;
    view.clearColor[0] = 0.05f;
    view.clearColor[1] = 0.06f;
    view.clearColor[2] = 0.08f;
    BrowserAction browserAction; // what the start screen asked for this frame; done after the frame
    view.ui = [&] {
        if (shell.hasProject()) {
            shell.draw();
        } else {
            browserAction = browser.draw();
        }
    };
    view.uiInput = &input;
    // the lit view with a procedural sky and the tonemapper: what the player shows for a scene, without the cvars
    view.environment.mode = stok::EnvironmentMode::Sky;
    view.post.enabled = true;
    view.post.exposureEv = 1.5f; // scenes come in physical units (the sun of the template is 3 lux): a fixed exposure keeps pictures reproducible

    std::optional<stok::InputScript> script;
    if (options.inputScript) {
        std::string error;
        script = stok::InputScript::load(*options.inputScript, &error);
        if (!script) {
            STOK_LOG_ERROR(Editor, "{}", error);
            return finish(EXIT_INPUT_FILE);
        }
        stats.setCounter("input.events", static_cast<int64_t>(script->eventCount()));
    }
    bool pointerCaptured = false; // relative mouse mode while the editor camera is dragged
    glm::mat4 previousViewProjection(1.0f);

    using Clock = std::chrono::steady_clock;
    auto lastFrame = Clock::now();
    const auto runStart = lastFrame;
    int64_t renderedFrames = 0;
    int64_t skippedFrames = 0;
    const auto saveLayout = [&](bool force) {
        if (const std::optional<std::string> text = shell.takeLayoutToSave(force)) {
            std::string error;
            if (!vfs.writeFile(LAYOUT_FILE, *text, &error)) {
                STOK_LOG_WARN(Editor, "cannot save the window layout: {}", error);
            }
        }
    };

    // --wait-for-cook (tests): after the requested frames, run on until the background cook has finished and its result was shown (at most 120 s)
    int64_t framesSinceCookDone = 0;
    const auto cookStillBusy = [&] {
        if (!options.waitForCook || !autoCooker) {
            return false;
        }
        return framesSinceCookDone < 10 && Clock::now() - runStart < std::chrono::seconds(120);
    };
    while (!options.frames || renderedFrames < *options.frames || cookStillBusy()) {
        stok::Window::pollEvents(script ? nullptr : &input); // a scripted run ignores the real devices
        const stok::WindowState &state = window->state();
        if (state.closeRequested || shell.closeRequested()) {
            if (scene && scene->dirty()) {
                STOK_LOG_WARN(Editor, "closing with unsaved scene changes (File > Save Scene, Ctrl+S, saves them)");
            }
            STOK_LOG_INFO(Editor, "closing");
            break;
        }
        if (state.minimized || (!options.headless && !state.focused)) { // do not render what nobody looks at
            ++skippedFrames;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            lastFrame = Clock::now();
            continue;
        }
        STOK_PROFILE_ZONE("editor frame");
        const auto frameStart = Clock::now();
        view.deltaSeconds = std::chrono::duration<float>(frameStart - lastFrame).count();
        lastFrame = frameStart;
        view.uiWindowWidth = static_cast<uint32_t>(state.width > 0 ? state.width : options.width);
        browserAction = {};
        console.poll();
        if (script) { // the scripted events of this frame happen before it is built, in file order
            for (const stok::ScriptedEvent &scripted : script->eventsFor(renderedFrames)) {
                input.apply(scripted.event);
            }
        }
        if (scene) {
            // the viewport panel's rectangle is the one of the previous frame (the UI is built inside renderFrame); it is the whole target before the first
            const float targetWidth = static_cast<float>(renderer->width()), targetHeight = static_cast<float>(renderer->height());
            const EditorShell::ViewportRect &rect = shell.viewportRect();
            const float x = rect.valid() ? rect.x : 0.0f, y = rect.valid() ? rect.y : 0.0f;
            const float width = rect.valid() ? rect.width : targetWidth, height = rect.valid() ? rect.height : targetHeight;

            EditorCameraSettings cameraSettings;
            cameraSettings.flySpeed = static_cast<float>(std::get<double>(cvars.info("editor.camera.fly_speed")->value));
            cameraSettings.lookSensitivity = static_cast<float>(std::get<double>(cvars.info("editor.camera.look_sensitivity")->value));
            editorCamera.update(input, shell.viewportHovered(), view.deltaSeconds, cameraSettings);
            if (const auto focus = scene->tools().takeFocusRequest()) { // F over the viewport
                editorCamera.focus(focus->center, focus->distance);
            }
            if (!options.headless && editorCamera.grabbing() != pointerCaptured) {
                pointerCaptured = editorCamera.grabbing();
                window->setRelativeMouseMode(pointerCaptured);
            }

            if (autoCooker) {
                // Task 12.1: what the background cooker finished replaces the fallback cube without a restart
                for (const stok::Guid &guid : autoCooker->poll()) {
                    scene->reloadAsset(guid);
                }
                const AutoCooker::Status cook = autoCooker->status();
                if (cook.runs != cookRunsSeen) {
                    cookRunsSeen = cook.runs;
                    scene->assetBrowser().refresh();
                }
                scene->assetBrowser().setCookStatus(cook.running, cook.text, cook.error);
                scene->assetBrowser().setCookProgress(cook.progress, cook.fraction);
                scene->assetBrowser().setCookActions([&] { autoCooker->cancel(); }, [&] { autoCooker->requestCook(); });
                framesSinceCookDone = cook.running || cook.runs == 0 ? 0 : framesSinceCookDone + 1;
            }
            scene->update(view.deltaSeconds, width / height);
            if (project && scene->dirty() != sceneDirtyShown) { // a * after the project name (status bar and window title) while the scene differs from the file
                sceneDirtyShown = scene->dirty();
                shell.setProjectName(project->name() + (sceneDirtyShown ? " *" : ""));
                window->setTitle("Stokbrot Editor - " + project->name() + (sceneDirtyShown ? " *" : ""));
            }
            view.list = scene->renderList();
            const glm::mat4 viewProjection = stok::cameraViewProjectionInRect(editorCamera.camera(), targetWidth, targetHeight, x, y, width, height);
            std::memcpy(view.list.camera.viewProjection, &viewProjection[0][0], sizeof(view.list.camera.viewProjection));
            std::memcpy(view.list.camera.previousViewProjection, &previousViewProjection[0][0], sizeof(view.list.camera.previousViewProjection));
            previousViewProjection = viewProjection;
            const glm::vec3 eye = editorCamera.position();
            view.list.camera.position[0] = eye.x;
            view.list.camera.position[1] = eye.y;
            view.list.camera.position[2] = eye.z;
            scene->tools().setView(viewProjection, eye, glm::vec2(targetWidth, targetHeight));
            if (view.list.lights.empty()) {
                view.list.lights = std::span<const stok::RenderLight>(&defaultSun, 1);
            }
            for (const stok::RenderLight &light : view.list.lights) { // the sky's sun follows the first directional light
                if (light.type == stok::LightType::Directional) {
                    for (int axis = 0; axis < 3; ++axis) {
                        view.environment.sunDirection[axis] = -light.direction[axis];
                    }
                    break;
                }
            }
            view.post.deltaSeconds = view.deltaSeconds;
        } else {
            view.list = {};
        }
        if (scene) {
            if (const std::optional<glm::ivec2> request = scene->tools().takePickRequest()) {
                // Task 6.5: the click of the last frame: draw the scene as entity ids (never shown) and read the pixel that was clicked
                stok::RenderView pickView = view;
                pickView.debugView = stok::DebugView::EntityId;
                pickView.offscreen = true;
                pickView.ui = nullptr;
                pickView.uiInput = nullptr;
                pickView.post.enabled = false;
                const float black[4] = {0.0f, 0.0f, 0.0f, 1.0f};
                std::memcpy(pickView.clearColor, black, sizeof(black));
                renderer->renderFrame(pickView, true);
                stok::ImageRgba8 picture;
                std::string error;
                stok::Entity hit = entt::null;
                if (!renderer->readLastCapture(&picture, &error)) {
                    STOK_LOG_ERROR(Editor, "cannot read the pick picture: {}", error);
                } else if (request->x >= 0 && request->y >= 0 && static_cast<uint32_t>(request->x) < picture.width && static_cast<uint32_t>(request->y) < picture.height) {
                    const uint8_t *pixel = picture.pixel(static_cast<uint32_t>(request->x), static_cast<uint32_t>(request->y));
                    hit = stok::entityFromPickId(scene->world(), static_cast<uint32_t>(pixel[0]) | (static_cast<uint32_t>(pixel[1]) << 8) | (static_cast<uint32_t>(pixel[2]) << 16));
                }
                scene->tools().pickResolved(hit);
            }
        }
        renderer->renderFrame(view, options.screenshot.has_value());
        saveLayout(false);

        if (browserAction.kind == BrowserAction::Kind::Open) {
            std::string error;
            if (openProject(browserAction.path, &error)) {
                browser.setMessage("", false);
            } else {
                browser.setMessage("Cannot open the project: " + error, true);
            }
        } else if (browserAction.kind == BrowserAction::Kind::Create) {
            const std::vector<TemplateInfo> templates = listTemplates(options.templatesDir ? *options.templatesDir : executableDirectory(argv[0]) / "templates");
            const auto chosen = std::find_if(templates.begin(), templates.end(), [&](const TemplateInfo &info) { return info.id == browserAction.templateId; });
            std::string error;
            if (chosen == templates.end()) {
                browser.setMessage("The template '" + browserAction.templateId + "' is gone.", true);
            } else if (const CreateProjectResult created = createProjectFromTemplate(*chosen, browserAction.parent, browserAction.name);
                       !created.projectFile) {
                browser.setMessage("Cannot create the project: " + created.error, true);
            } else if (openProject(*created.projectFile, &error)) {
                ++projectsCreated;
                browser.setMessage("", false);
            } else {
                browser.setMessage("The project was created but cannot be opened: " + error, true);
            }
        }
        if (shell.takeProjectSettingsRequest()) {
            projectSettings.open();
        }
        if (shell.takeCloseProjectRequest()) {
            closeProject();
        }
        // tests: what a person would click, at a frame (the Cancel button, File > Close Project, opening another project from the start screen)
        if (options.testCancelCookFrame && renderedFrames == *options.testCancelCookFrame && autoCooker) {
            autoCooker->cancel();
        }
        if (options.testCloseProjectFrame && renderedFrames == *options.testCloseProjectFrame && project) {
            if (options.testSwitchProject) {
                std::string error;
                if (!openProject(*options.testSwitchProject, &error)) {
                    STOK_LOG_ERROR(Editor, "--test-switch-project: {}", error);
                }
            } else {
                closeProject();
            }
        }
        input.endFrame();
        STOK_PROFILE_FRAME();
        const double frameMs = std::chrono::duration<double, std::milli>(Clock::now() - frameStart).count();
        stats.addFrame(frameMs);
        console.recordFrame(frameMs);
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
            perfPanel.recordFrame(std::move(sample));
        }
        ++renderedFrames;
        if (options.headless) { // no vsync to wait for
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    stats.setCounter("editor.skipped_frames", skippedFrames);
    saveLayout(true);

    if (options.screenshot) {
        std::string error;
        stok::ImageRgba8 picture;
        if (renderedFrames == 0) {
            STOK_LOG_ERROR(Editor, "cannot take a screenshot: no frame was rendered");
            return finish(EXIT_RUNTIME_FAILURE);
        }
        if (!renderer->readLastCapture(&picture, &error) || !stok::writePng(*options.screenshot, picture, &error)) {
            STOK_LOG_ERROR(Editor, "cannot save the screenshot: {}", error);
            return finish(EXIT_RUNTIME_FAILURE);
        }
        STOK_LOG_INFO(Editor, "screenshot {}x{} saved to {}", picture.width, picture.height, options.screenshot->string());
    }
    std::printf("stok_editor: ran %lld frame(s)\n", static_cast<long long>(renderedFrames));
    return finish(EXIT_OK);
}
