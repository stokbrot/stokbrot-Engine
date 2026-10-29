#include "auto_cooker.hpp"
#include "code_menu.hpp"
#include "command_line.hpp"
#include "console_panel.hpp"
#include "editor_camera.hpp"
#include "editor_scene.hpp"
#include "editor_shell.hpp"
#include "exit_codes.hpp"
#include "perf_panel.hpp"
#include "player_process.hpp"
#include "primitives.hpp"
#include "project_browser.hpp"
#include "project_settings.hpp"
#include "project_templates.hpp"
#include "ui_documents.hpp"
#include "scene_files.hpp"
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

#include <imgui.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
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

// Folder of the running executable; engine_assets/ and templates/ are copied next to it by the
// build.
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
fs::path defaultUserDirectory() {
    return fs::path(environmentVariable("APPDATA").value_or(fs::temp_directory_path().string())) /
           "Stokbrot" / "editor";
}

// Where the project browser puts a new project unless told otherwise: Documents/Stokbrot Projects.
fs::path defaultProjectsDirectory() {
    const fs::path home =
        environmentVariable("USERPROFILE").value_or(environmentVariable("HOME").value_or("."));
    return home / "Documents" / "Stokbrot Projects";
}

// --list-templates and --new-project: no window, no GPU.
int runTemplateJob(const stok::editor::CommandLine &options, const char *argv0) {
    using namespace stok::editor;
    const fs::path root =
        options.templatesDir ? *options.templatesDir : executableDirectory(argv0) / "templates";
    const std::vector<TemplateInfo> templates = listTemplates(root);
    if (options.listTemplates) {
        for (const TemplateInfo &info : templates) {
            std::printf("%s\t%s\t%s\n", info.id.c_str(), info.name.c_str(),
                        info.description.c_str());
        }
        if (!options.newProject) {
            return templates.empty() ? EXIT_INPUT_FILE : EXIT_OK;
        }
    }
    const std::string wantedId = canonicalTemplateId(options.templateId);
    const auto found = std::find_if(templates.begin(), templates.end(), [&](const TemplateInfo &info) { return info.id == wantedId; });
    if (found == templates.end()) {
        std::fprintf(stderr, "stok_editor: no template '%s' in %s\n", options.templateId.c_str(),
                     root.string().c_str());
        return EXIT_INPUT_FILE;
    }
    const CreateProjectResult created = createProjectFromTemplate(
        *found, options.directory.value_or(fs::current_path()), *options.newProject);
    if (!created.projectFile) {
        std::fprintf(stderr, "stok_editor: cannot create the project: %s\n", created.error.c_str());
        return created.badArguments ? EXIT_USAGE : EXIT_RUNTIME_FAILURE;
    }
    std::printf("%s\n", created.projectFile->string().c_str());
    return EXIT_OK;
}

stok::editor::ViewportTools::SnapCVars g_snapCVars; // the editor.snap.* handles, set by registerEditorCameraCVars

// Task 6.2: the editor camera's tunables (rule 9: tunables are cvars)
void registerEditorCameraCVars(stok::CVarRegistry &registry) {
    if (registry.exists("editor.camera.fly_speed")) {
        return;
    }
    const auto range = [](double low, double high) {
        return [low, high](const stok::CVarValue &value) -> std::string {
            const double v = std::get<double>(value);
            return (v >= low && v <= high)
                       ? std::string()
                       : "must be between " + std::to_string(low) + " and " + std::to_string(high);
        };
    };
    registry.add<double>("editor.camera.fly_speed", 4.0,
                         "Viewport camera fly speed in metres per second (Task 6.2; LeftShift is "
                         "4x, the wheel scales it)",
                         stok::CVAR_NONE, range(0.01, 1000.0));
    registry.add<bool>("editor.code.auto_build", true,
                       "Build the game code when a file in code/src/ is saved and reload the module after a good build (decision 118)",
                       stok::CVAR_NONE);
    registry.add<bool>("editor.auto_cook", true,
                       "Cook the project's assets in the background when a project opens and when "
                       "files in assets/ change (Editor round 1, decision 099)",
                       stok::CVAR_NONE);
    g_snapCVars.enabled = registry.add<bool>("editor.snap.enabled", false, "Snap gizmo drags to a grid (the magnet in the Viewport toolbar; Ctrl flips it while dragging)",
                       stok::CVAR_NONE);
    g_snapCVars.move = registry.add<double>("editor.snap.move", 0.5, "Move snap step in metres", stok::CVAR_NONE, range(0.01, 100.0));
    g_snapCVars.rotateDegrees = registry.add<double>("editor.snap.rotate", 15.0, "Rotate snap step in degrees", stok::CVAR_NONE, range(0.1, 180.0));
    g_snapCVars.scale = registry.add<double>("editor.snap.scale", 0.1, "Scale snap step (a scale factor)", stok::CVAR_NONE, range(0.01, 10.0));
    registry.add<double>("editor.camera.look_sensitivity", 0.003,
                         "Viewport camera mouse look in radians per raw mouse count (Task 6.2)",
                         stok::CVAR_NONE, range(0.00001, 0.1));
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
    std::unique_ptr<EditorScene>
        scene; // the open project's start scene; destroyed before the renderer
    std::unique_ptr<stok::GameModuleHost> moduleHost; // Task 8.2 / U7: the open project's module, loaded from a shadow copy so a build can
                                                      // overwrite the original, and reloaded after Code > Build Code
    int moduleHostSerial = 0;
    bool moduleReloadPending = false; // a build finished while Play ran: reload after Stop
    CodeMenu codeMenu;                // U7
    CodeMenu::setOpenSourceEnabled(!options.headless);
    EditorCamera editorCamera;
    stok::RenderLight defaultSun = {.type = stok::LightType::Directional,
                                    .direction = {0.35f, -0.55f, -0.75f},
                                    .intensity = 3.0f}; // a scene with no light
    const fs::path userDir = options.userDir ? *options.userDir : defaultUserDirectory();
    EditorShell shell;
    ProjectBrowser browser;
    std::optional<stok::Project> project;
    ConsolePanel console(cvars, options.headless ? stok::LogLevel::Warn : stok::LogLevel::Info);
    ProjectSettings projectSettings;
    // Task 10.0: the Performance panel; the player and the benchmarks sit next to the editor
    std::optional<AutoCooker> autoCooker; // Editor round 1: cooks the open project's assets in the
                                          // background (declared after the scene: stops first)
    int64_t cookRunsSeen = 0;
    std::string saveNotice; // File > Save Scene: shown in the status bar for a few seconds
    bool saveNoticeIsError = false;
    bool sceneDirtyShown = false; // whether the project name shows the unsaved-changes star
    std::string sceneLabelShown;  // the scene name in the title
    SceneFiles sceneFiles; // Task 13.2 / 13.3: which scene is open, New / Open / Save As and the
                           // unsaved-changes question
    PlayerProcess playerProcess; // Task 13.1: "Play in Player"
    // Task 12.2: File > Export runs `stok_cooker export --zip` as a child process
    PlayerProcess exportProcess("the export", "editor.export_process");
    std::function<bool(const std::string &)> startExport; // set below, once the project is known
    bool wantExportPopup = false;
    bool exportWasRunning = false;
    std::string exportFolder;
    std::string exportError;
    int64_t exportStarts = 0;
    int64_t exportFailures = 0;
    bool quitConfirmed = false; // the close request was answered (nothing unsaved, Save or Discard)
    bool testCloseRequested = false;
    std::string testClipboard; // --test-do copy / paste (Task 13.6)
    bool playCaptured =
        false; // Play: the viewport holds the mouse (a click starts it, Esc ends it)
    std::chrono::steady_clock::time_point saveNoticeTime;
    PerfPanel perfPanel(executableDirectory(argv[0]) / "stok_player.exe",
                        executableDirectory(argv[0]) / "engine_assets" / "bench", userDir / "perf");
    int64_t perfDrawCalls = 0;
    int64_t perfTriangles = 0;
    std::vector<fs::path> recentProjects;
    int64_t projectsOpened = 0;
    int64_t projectsCreated = 0;
    int64_t projectsClosed = 0;
    int64_t openFailures = 0;

    const auto finish = [&](int exitCode) {
        while (options.headless && exportProcess.running()) { // tests: end with the export's result
            exportProcess.poll();
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        exportProcess.poll();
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
        sceneFiles.publishStats(stats);
        playerProcess.publishStats(stats);
        exportProcess.publishStats(stats);
        stats.setCounter("editor.export.starts", exportStarts);
        stats.setCounter("editor.export.failures", exportFailures);
        if (moduleHost) {
            moduleHost->publishStats(stats);
            if (moduleHost->module()) {
                moduleHost->module()->publishStats(stats);
            }
        }
        codeMenu.publishStats(stats);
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
        if (!vfs.mountFolder("engine", executableDirectory(argv[0]) / "engine_assets", 0, false,
                             &error) ||
            !vfs.mountFolder("user", userDir, 0, true, &error) ||
            !vfs.mountFolder("cache", userDir / "cache", 0, true, &error)) {
            STOK_LOG_WARN(Editor, "{}", error);
        }
    }

    // Task 6.8: the Console panel (log, cvars, stats) and the Project Settings window belong to the
    // editor, not to a project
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
    console.setOpenHandler([](const std::string &file, int line) { CodeMenu::openSource(file, line); });
    // decision 120: Create > UI Document in the Assets panel (and --test-do new_ui) writes ui/<name>.rml + .rcss and opens the .rml
    const auto createUiDocumentHere = [&](const std::string &name, stok::editor::UiKind kind, std::string *uiError) {
        if (!project) {
            *uiError = "no project is open.";
            return false;
        }
        const fs::path templatesRoot = options.templatesDir ? *options.templatesDir : executableDirectory(argv[0]) / "templates";
        fs::path rml;
        if (!stok::editor::createUiDocument(templatesRoot, project->rootDirectory(), name, kind, &rml, uiError)) {
            return false;
        }
        saveNotice = "Created ui/" + name + ".rml and .rcss.";
        saveNoticeIsError = false;
        saveNoticeTime = std::chrono::steady_clock::now();
        CodeMenu::openSource(rml.string(), 1);
        return true;
    };
    codeMenu.setNotify([&](std::string text, bool isError) {
        saveNotice = std::move(text);
        saveNoticeIsError = isError;
        saveNoticeTime = std::chrono::steady_clock::now();
    });
    shell.setPanelContent("Performance",
                          [&] { perfPanel.draw(project ? project->rootDirectory() : fs::path()); });
    if (options.perfPanel) {
        shell.openPanel("Performance");
    }
    shell.setOverlay([&] {
        projectSettings.draw(project ? &*project : nullptr);
        codeMenu.drawWindows();
        if (project) {
            sceneFiles.draw();
        }
        if (wantExportPopup) {
            ImGui::OpenPopup("Export Game");
            wantExportPopup = false;
        }
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        if (ImGui::BeginPopupModal("Export Game", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::TextUnformatted("Target folder (must not exist or be empty). A .zip is written next to it:");
            ImGui::SetNextItemWidth(520.0f);
            char buffer[512];
            std::snprintf(buffer, sizeof(buffer), "%s", exportFolder.c_str());
            if (ImGui::InputText("##exportFolder", buffer, sizeof(buffer))) {
                exportFolder = buffer;
            }
            ImGui::Spacing();
            if (ImGui::Button("Export", ImVec2(100, 0))) {
                if (startExport && startExport(exportFolder)) {
                    ImGui::CloseCurrentPopup();
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel", ImVec2(100, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
                ImGui::CloseCurrentPopup();
            }
            if (!exportError.empty()) {
                ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f), "%s", exportError.c_str());
            }
            ImGui::EndPopup();
        }
    });

    // Task 13.4: + Entity > 3D Objects: the shape's files are written into the project the first
    // time, then the entity is one undo step
    const auto addPrimitive = [&](PrimitiveKind kind) {
        if (!scene || !project || scene->playState() != EditorScene::PlayState::Stopped) {
            return;
        }
        std::string error;
        bool written = false;
        if (!ensurePrimitiveAssets(project->rootDirectory(), kind, &error, &written)) {
            STOK_LOG_ERROR(Editor, "{}", error);
            saveNotice = error;
            saveNoticeIsError = true;
            saveNoticeTime = std::chrono::steady_clock::now();
            return;
        }
        if (written && autoCooker) {
            autoCooker->requestCook(); // the cook turns the new .glb into the model the
                                       // MeshRenderer names
        }
        scene->editing().select(
            scene->editing().createPrimitive(primitiveName(kind), primitiveGuid(kind), entt::null,
                                                true, kind == PrimitiveKind::Sphere,
                                                kind == PrimitiveKind::Plane));
    };

    // Task 13.1: "Play in Player": save the open scene, then run stok_player.exe on it in a window
    // of its own
    const auto launchPlayer = [&] {
        if (!scene || !project) {
            return;
        }
        const auto notice = [&](std::string text, bool isError) {
            saveNotice = std::move(text);
            saveNoticeIsError = isError;
            saveNoticeTime = std::chrono::steady_clock::now();
        };
        if (scene->playState() != EditorScene::PlayState::Stopped) {
            notice("Stop Play first.", true);
            return;
        }
        if (playerProcess.running()) {
            notice("The player is running already.", true);
            return;
        }
        if (sceneFiles.current().empty()) {
            notice("Give the scene a name first (File > Save Scene As).", true);
            sceneFiles.openSaveAs();
            return;
        }
        std::string error;
        if (scene->dirty() &&
            !scene->save(project->rootDirectory() / sceneFiles.current(), &error)) {
            notice("Save failed: " + error, true);
            return;
        }
        const fs::path exe = executableDirectory(argv[0]) / "stok_player.exe";
        if (!fs::exists(exe)) {
            notice("stok_player.exe is not next to the editor.", true);
            STOK_LOG_ERROR(Editor, "play in player: {} does not exist", exe.string());
            return;
        }
        std::vector<std::string> arguments = {
            "--project", project->projectFile().string(), "--scene",
            (project->rootDirectory() / sceneFiles.current()).string()};
        if (options.headless) { // tests: no window
            arguments.insert(arguments.end(), {"--headless", "--frames", "90"});
        }
        if (!playerProcess.start(exe, arguments, &error)) {
            notice(error, true);
            STOK_LOG_ERROR(Editor, "play in player: {}", error);
            return;
        }
        notice("Started the player on " + sceneFiles.current(), false);
    };

    startExport = [&](const std::string &folder) {
        exportError.clear();
        if (!project) {
            return false;
        }
        const auto fail = [&](std::string text) {
            exportError = std::move(text);
            ++exportFailures;
            STOK_LOG_ERROR(Editor, "export: {}", exportError);
            return false;
        };
        if (exportProcess.running()) {
            return fail("An export is running already.");
        }
        if (folder.empty()) {
            return fail("Give a target folder.");
        }
        const fs::path cooker = executableDirectory(argv[0]) / "stok_cooker.exe";
        if (!fs::exists(cooker)) {
            return fail("stok_cooker.exe is not next to the editor.");
        }
        std::string error;
        if (!exportProcess.start(cooker,
                                 {"export", "--project", project->rootDirectory().string(), "--out", folder, "--bin",
                                  executableDirectory(argv[0]).string(), "--zip"},
                                 &error)) {
            return fail(error);
        }
        ++exportStarts;
        exportWasRunning = true;
        saveNotice = "Exporting to " + folder + " ...";
        saveNoticeIsError = false;
        saveNoticeTime = std::chrono::steady_clock::now();
        STOK_LOG_INFO(Editor, "export started into {}", folder);
        return true;
    };

    // The viewport's scene: the project's start scene in a world of its own, seen from the scene's
    // camera until the editor camera moves.
    const auto startScene = [&] {
        shell.setEditMenu(nullptr);
        shell.setCodeMenu(nullptr);
        shell.setFileMenu(nullptr);
        shell.setSaveHandler(nullptr);
        shell.setPanelContent("Assets", nullptr);
        shell.setPanelContent("Material", nullptr);
        shell.setPanelContent("Viewport", nullptr);
        shell.setPanelContent("Hierarchy",
                              nullptr); // the panels hold the scene: let go before it is destroyed
        shell.setPanelContent("Inspector", nullptr);
        scene.reset();
        if (!renderer || !project) {
            return;
        }
        scene = std::make_unique<EditorScene>(*renderer, vfs);
        scene->editing().setProjectRoot(project->rootDirectory());
        scene->setAudioDevice(
            !options.headless); // Task 13.1: Play makes sound only in a shown editor
        std::string error;
        // the project's game module: its components must be known before the scene file is read. A
        // module that is missing or does not match is a logged error; the project opens without it.
        const fs::path moduleFile =
            stok::findGameModuleFile(*project, {executableDirectory(argv[0])});
        moduleHost.reset(); // the scene is new: the module registers into it again (the old library stays loaded, see GameModule)
        const bool moduleBuilt = !moduleFile.empty() && fs::exists(moduleFile);
        const bool hasCode = fs::exists(codeDirectoryOf(project->rootDirectory()) / "CMakeLists.txt");
        if (!moduleBuilt && hasCode) {
            // decision 118: a project with code but no built module builds it now (below, once the Code menu knows the project)
            STOK_LOG_INFO(Editor, "game code not built yet, building now");
        }
        if (moduleBuilt || (!moduleFile.empty() && !hasCode)) {
            if (moduleHostSerial == 0) {
                std::error_code cleanup;
                fs::remove_all(userDir / "module_shadow", cleanup); // copies of earlier editor runs
            }
            moduleHost = std::make_unique<stok::GameModuleHost>(
                moduleFile, userDir / "module_shadow" / std::to_string(++moduleHostSerial));
            if (!moduleHost->load(scene->types(), scene->world(), &error)) {
                STOK_LOG_ERROR(Editor, "game module: {}", error);
                moduleHost.reset();
            }
        }
        {
            const auto moduleSetting = project->setting("gameModule");
            const std::string *moduleName = moduleSetting ? std::get_if<std::string>(&*moduleSetting) : nullptr;
            codeMenu.setProject(project->rootDirectory(), moduleName ? *moduleName : std::string(), executableDirectory(argv[0]));
            // decision 119: any project can get game code; the first New Component or Build Code adds the scaffold and settings.gameModule
            codeMenu.setEnsureCode([&](std::string *module, std::string *codeError) {
                if (!project) {
                    return false;
                }
                const fs::path templatesRoot = options.templatesDir ? *options.templatesDir : executableDirectory(argv[0]) / "templates";
                if (!stok::editor::addCodeScaffold(templatesRoot, project->rootDirectory(), project->name(), module, codeError)) {
                    return false;
                }
                project->setSetting("gameModule", *module);
                return project->save(codeError);
            });
        }
        shell.setCodeMenu([&] { codeMenu.drawMenu(); });
        if (!moduleBuilt && hasCode && hasComponentSources(project->rootDirectory()) && std::get<bool>(cvars.info("editor.code.auto_build")->value)) {
            codeMenu.startAutoBuild(nullptr);
        }
        const fs::path file = project->rootDirectory() / project->startScene();
        if (!scene->load(file, &error)) {
            STOK_LOG_WARN(Editor, "cannot show the start scene: {}", error);
            sceneFiles.setCurrent({}); // an empty world with no file yet
        } else {
            sceneFiles.setCurrent(project->startScene());
        }
        playCaptured = false;
        scene->tools().setSnapCVars(g_snapCVars);
        scene->panels().setPrimitiveHandler(addPrimitive);
        shell.setEditMenu([&] { scene->panels().drawEditMenu(); });
        shell.setFileMenu([&] {
            sceneFiles.drawMenuItems();
            if (ImGui::MenuItem("Play Standalone", nullptr, false, !playerProcess.running())) {
                launchPlayer();
            }
            if (ImGui::MenuItem("Stop Standalone", nullptr, false, playerProcess.running())) {
                playerProcess.terminate();
            }
            if (ImGui::MenuItem("Export Game...", nullptr, false, !exportProcess.running())) {
                if (exportFolder.empty()) {
                    exportFolder = (project->rootDirectory().parent_path() / (project->rootDirectory().filename().string() + "_export")).string();
                }
                exportError.clear();
                wantExportPopup = true;
            }
            ImGui::Separator();
        });
        shell.setSaveHandler([&] { sceneFiles.saveCurrentOrAsk(); });
        ViewportTools::SceneControls sceneControls;
        sceneControls.sceneName = [&]() -> std::string {
            return (sceneFiles.current().empty() ? "Untitled" : sceneFiles.current()) +
                   (scene->dirty() ? " *" : "");
        };
        sceneControls.listScenes = [&] { return SceneFiles::listScenes(project->rootDirectory()); };
        sceneControls.openScene = [&](const std::string &file) {
            if (file != sceneFiles.current()) {
                sceneFiles.request(SceneFiles::Action::OpenScene, file);
            }
        };
        sceneControls.renameScene = [&](const std::string &file) { sceneFiles.openRename(file); };
        sceneControls.deleteScene = [&](const std::string &file) { sceneFiles.openDelete(file); };
        sceneControls.playerRunning = [&] { return playerProcess.running(); };
        sceneControls.stopPlayer = [&] { playerProcess.terminate(); };
        sceneControls.playInPlayer = launchPlayer;
        scene->tools().setSceneControls(std::move(sceneControls));
        shell.setPanelContent("Viewport", [&] {
            scene->tools().draw();
            if (scene->playState() != EditorScene::PlayState::Stopped) {
                scene->overlay().draw(); // the game's prompt and popups (decision 108)
            }
        });
        shell.setPanelContent("Assets", [&] { scene->assetBrowser().draw(); });
        shell.setPanelContent("Material", [&] { scene->materialEditor().draw(&scene->assetBrowser().database()); });
        scene->tools().setMaterialCheck([&](stok::Guid guid) {
            const stok::AssetRecord *record = scene->assetBrowser().database().find(guid);
            return record != nullptr && record->type == stok::AssetType::Material;
        });
        shell.setPanelContent("Hierarchy", [&] { scene->panels().drawHierarchy(); });
        shell.setPanelContent("Inspector", [&] { scene->panels().drawInspector(); });
        const std::optional<stok::Camera> &pose = scene->sceneCamera();
        editorCamera.reset(pose ? pose->position : glm::vec3(0.0f, 3.0f, 8.0f),
                           pose ? pose->target : glm::vec3(0.0f));
    };

    // Opens a project: mounts project:// (replacing the previous project's mount), names the window
    // and moves the project to the top of the recent list. On failure nothing changes and the
    // message says why.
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
        // the cooked assets of a project live in its .cache, where stok_cooker and the player put
        // and look for them (Task 6.6)
        std::error_code cacheError;
        fs::create_directories(project->rootDirectory() / ".cache", cacheError);
        std::string cacheMountError;
        if (!vfs.mountFolder("cache", project->rootDirectory() / ".cache", 0, true,
                             &cacheMountError)) {
            STOK_LOG_WARN(Editor, "{}", cacheMountError);
        }
        // Editor round 1 (decision 099): cook what is not cooked yet, in the background; the status bar
        // and the Assets panel show how it goes
        if (std::get<bool>(cvars.info("editor.auto_cook")->value)) {
            const fs::path cookerExe = executableDirectory(argv[0]) / "stok_cooker.exe";
            AutoCooker::Config cookConfig{.cookerExe = cookerExe,
                                          .projectFolder = project->rootDirectory()};
            { // tests: a slow cook of a small project
                char *delay = nullptr;
                size_t delayLength = 0;
                if (_dupenv_s(&delay, &delayLength, "STOK_TEST_COOK_DELAY_MS") == 0 &&
                    delay != nullptr) {
                    cookConfig.testDelayMs =
                        static_cast<uint32_t>(std::strtoul(delay, nullptr, 10));
                    std::free(delay);
                }
            }
            autoCooker.emplace(std::move(cookConfig));
            cookRunsSeen = 0;
        }
        saveNotice.clear();
        shell.setStatusProvider([&]() -> std::pair<std::string, bool> {
            if (!saveNotice.empty() &&
                std::chrono::steady_clock::now() - saveNoticeTime < std::chrono::seconds(5)) {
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
                return {"Cooking " + std::to_string(scene->assetBrowser().pendingCook()) +
                            " asset(s)...",
                        false};
            }
            return {status.text, status.error};
        });
        shell.setProjectName(project->name());
        sceneDirtyShown = false;
        sceneLabelShown = "?"; // not a scene name: the title is rebuilt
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
        STOK_LOG_INFO(Editor, "opened project '{}' ({})", project->name(),
                      project->projectFile().string());
        return true;
    };
    const auto closeProject = [&] {
        if (!project) {
            return;
        }
        projectSettings.close();
        shell.setEditMenu(nullptr);
        shell.setCodeMenu(nullptr);
        shell.setFileMenu(nullptr);
        shell.setSaveHandler(nullptr);
        shell.setPanelContent("Assets", nullptr);
        shell.setPanelContent("Material", nullptr);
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
        sceneLabelShown = "?"; // not a scene name: the title is rebuilt
        if (window) {
            window->setTitle("Stokbrot Editor");
        }
        ++projectsClosed;
    };

    std::function<void(SceneFiles::Action, const std::string &)> performNow;
    std::vector<std::pair<SceneFiles::Action, std::string>> queuedActions;
    {
        SceneFiles::Hooks hooks;
        hooks.dirty = [&] { return scene && scene->dirty(); };
        hooks.projectRoot = [&] { return project ? project->rootDirectory() : fs::path(); };
        hooks.startScene = [&] { return project ? project->startScene() : std::string(); };
        hooks.setStartScene = [&](const std::string &relative, std::string *error) {
            return project && project->setStartScene(relative, error) && project->save(error);
        };
        hooks.save = [&](const std::string &relative, std::string *error) {
            if (!scene || !project) {
                *error = "no scene";
                return false;
            }
            const fs::path file = project->rootDirectory() / relative;
            std::error_code ec;
            fs::create_directories(file.parent_path(), ec);
            if (!scene->save(file, error)) {
                STOK_LOG_ERROR(Editor, "save scene: {}", *error);
                return false;
            }
            return true;
        };
        hooks.notify = [&](const std::string &text, bool isError) {
            saveNotice = text;
            saveNoticeIsError = isError;
            saveNoticeTime = std::chrono::steady_clock::now();
        };
        hooks.cancelled = [&] {
            window->cancelClose();
            shell.cancelClose();
            testCloseRequested = false;
        };
        // a confirmed action runs after the frame was drawn (the panels hold the scene while the UI
        // is built)
        hooks.perform = [&](SceneFiles::Action action, const std::string &argument) {
            queuedActions.emplace_back(action, argument);
        };
        performNow = [&](SceneFiles::Action action, const std::string &argument) {
            std::string error;
            switch (action) {
            case SceneFiles::Action::NewScene:
                if (scene && scene->newScene(&error)) {
                    sceneFiles.setCurrent({});
                    sceneFiles.openSaveAs(); // a new scene gets its name (and file) at once
                    editorCamera.reset(glm::vec3(0.0f, 3.0f, 8.0f), glm::vec3(0.0f));
                } else {
                    STOK_LOG_ERROR(Editor, "new scene: {}", error);
                }
                break;
            case SceneFiles::Action::OpenScene:
                if (scene && scene->openScene(project->rootDirectory() / argument, &error)) {
                    sceneFiles.setCurrent(argument);
                    const std::optional<stok::Camera> &pose = scene->sceneCamera();
                    editorCamera.reset(pose ? pose->position : glm::vec3(0.0f, 3.0f, 8.0f),
                                       pose ? pose->target : glm::vec3(0.0f));
                } else {
                    saveNotice = "Cannot open " + argument + ": " + error;
                    saveNoticeIsError = true;
                    saveNoticeTime = std::chrono::steady_clock::now();
                    STOK_LOG_ERROR(Editor, "open scene: {}", error);
                }
                break;
            case SceneFiles::Action::Quit:
                quitConfirmed = true;
                break;
            case SceneFiles::Action::CloseProject:
                closeProject();
                break;
            case SceneFiles::Action::None:
                break;
            }
        };
        sceneFiles.setHooks(std::move(hooks));
    }

    {
        const std::optional<std::string> saved =
            vfs.exists(RECENT_FILE) ? vfs.readText(RECENT_FILE, nullptr) : std::nullopt;
        recentProjects = parseRecentProjects(saved.value_or(std::string()));
        browser.setRecent(recentProjects);
        browser.setTemplates(listTemplates(options.templatesDir
                                               ? *options.templatesDir
                                               : executableDirectory(argv[0]) / "templates"));
        browser.setDefaultParent(options.directory ? *options.directory
                                                   : defaultProjectsDirectory());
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
        window = stok::Window::create(
            {.title = project ? "Stokbrot Editor - " + project->name() : "Stokbrot Editor",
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

        gpu = stok::GpuDevice::create(
            {.appName = "Stokbrot Editor",
             .validation = std::get<bool>(cvars.info("gpu.validation")->value),
             .syncValidation = std::get<bool>(cvars.info("gpu.sync_validation")->value),
             .window = options.headless ? nullptr : window.get()},
            &error);
        if (!gpu) {
            STOK_LOG_ERROR(Editor, "cannot create the GPU device: {}", error);
            return finish(EXIT_RUNTIME_FAILURE);
        }
        stats.setRunValue("gpu.device", gpu->info().name);

        // the target has the size of the window in pixels; the window resizing does not resize it
        // yet (Task 6.2 gives the viewport its own target)
        const stok::WindowState &size = window->state();
        renderer = stok::Renderer::create(
            *gpu,
            {.width = static_cast<uint32_t>(size.pixelWidth > 0 ? size.pixelWidth : options.width),
             .height =
                 static_cast<uint32_t>(size.pixelHeight > 0 ? size.pixelHeight : options.height),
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
        const std::optional<std::string> saved =
            vfs.exists(LAYOUT_FILE) ? vfs.readText(LAYOUT_FILE, nullptr) : std::nullopt;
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
    // the lit view with a procedural sky and the tonemapper: what the player shows for a scene,
    // without the cvars
    view.environment.mode = stok::EnvironmentMode::Sky;
    view.post.enabled = true;
    view.post.exposureEv = 1.5f; // scenes come in physical units (the sun of the template is 3
                                 // lux): a fixed exposure keeps pictures reproducible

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

    // --wait-for-cook (tests): after the requested frames, run on until the background cook has
    // finished and its result was shown (at most 120 s)
    int64_t framesSinceCookDone = 0;
    const auto cookStillBusy = [&] {
        if (!options.waitForCook || !autoCooker) {
            return false;
        }
        return framesSinceCookDone < 10 && Clock::now() - runStart < std::chrono::seconds(120);
    };
    while (!options.frames || renderedFrames < *options.frames || cookStillBusy()) {
        stok::Window::pollEvents(script ? nullptr
                                        : &input); // a scripted run ignores the real devices
        const stok::WindowState &state = window->state();
        if ((state.closeRequested || shell.closeRequested() || testCloseRequested) &&
            !sceneFiles.asking()) {
            // Task 13.3: unsaved scene changes are asked about first; Cancel takes the request back
            window->cancelClose();
            shell.cancelClose();
            testCloseRequested = false;
            sceneFiles.request(SceneFiles::Action::Quit);
        } else if (state.closeRequested || shell.closeRequested()) {
            window->cancelClose(); // the question is open already
            shell.cancelClose();
        }
        if (quitConfirmed ||
            (!queuedActions.empty() && queuedActions.front().first == SceneFiles::Action::Quit)) {
            STOK_LOG_INFO(Editor, "closing");
            break;
        }
        if (state.minimized ||
            (!options.headless && !state.focused)) { // do not render what nobody looks at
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
            // the viewport panel's rectangle is the one of the previous frame (the UI is built
            // inside renderFrame); it is the whole target before the first
            const float targetWidth = static_cast<float>(renderer->width()),
                        targetHeight = static_cast<float>(renderer->height());
            const EditorShell::ViewportRect &rect = shell.viewportRect();
            const float x = rect.valid() ? rect.x : 0.0f, y = rect.valid() ? rect.y : 0.0f;
            const float width = rect.valid() ? rect.width : targetWidth,
                        height = rect.valid() ? rect.height : targetHeight;

            EditorCameraSettings cameraSettings;
            cameraSettings.flySpeed =
                static_cast<float>(std::get<double>(cvars.info("editor.camera.fly_speed")->value));
            cameraSettings.lookSensitivity = static_cast<float>(
                std::get<double>(cvars.info("editor.camera.look_sensitivity")->value));
            const bool playing = scene->playState() != EditorScene::PlayState::Stopped;
            editorCamera.update(input, shell.viewportHovered() && !playing, view.deltaSeconds,
                                cameraSettings);
            if (const auto focus = scene->tools().takeFocusRequest()) { // F over the viewport
                editorCamera.focus(focus->center, focus->distance);
            }
            // Task 13.1: during Play the game gets the keys and the mouse while the pointer is over
            // the Viewport; holding the right mouse button captures the pointer for mouse look (as
            // in the player), releasing it gives the pointer back (Task 13.1, round 2) a click in
            // the Viewport while playing captures the mouse for the game, Esc gives it back (and so
            // does Stop or Pause)
            if (!playing || scene->playState() != EditorScene::PlayState::Playing ||
                input.pressed(stok::Key::Escape)) {
                playCaptured = false;
            } else if (shell.viewportHovered() && input.pressed(stok::MouseButton::Left)) {
                playCaptured = true;
            }
            const bool gameInput = playing &&
                                   scene->playState() == EditorScene::PlayState::Playing &&
                                   (shell.viewportHovered() || playCaptured);
            const bool wantCapture =
                playing ? (gameInput && (playCaptured || input.down(stok::MouseButton::Right)))
                        : editorCamera.grabbing();
            if (!options.headless && wantCapture != pointerCaptured) {
                pointerCaptured = wantCapture;
                window->setRelativeMouseMode(pointerCaptured);
            }

            if (autoCooker) {
                // Editor round 1: what the background cooker finished replaces the fallback cube without
                // a restart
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
                scene->assetBrowser().setCookActions([&] { autoCooker->cancel(); },
                                                     [&] { autoCooker->requestCook(); });
                AssetBrowser::CreateActions create;
                create.newScene = [&] { sceneFiles.request(SceneFiles::Action::NewScene); };
                create.newComponent = [&] { codeMenu.openComponentWindow(); };
                create.newUiDocument = createUiDocumentHere;
                create.openFile = [](const std::string &file) { CodeMenu::openSource(file, 1); };
                create.newMaterial = [&](const std::string &name, std::string *materialError) {
                    return scene->materialEditor().create(name, materialError);
                };
                create.openMaterial = [&](const std::string &path) {
                    std::string materialError;
                    if (!scene->materialEditor().open(path, &materialError)) {
                        STOK_LOG_ERROR(Editor, "cannot open material: {}", materialError);
                    }
                };
                create.projectRoot = project ? project->rootDirectory() : fs::path();
                scene->materialEditor().setProjectRoot(create.projectRoot);
                scene->assetBrowser().setCreateActions(std::move(create));
                framesSinceCookDone = cook.running || cook.runs == 0 ? 0 : framesSinceCookDone + 1;
            }
            scene->update(view.deltaSeconds, width / height, gameInput ? &input : nullptr);
            if (scene->materialEditor().takeShowRequest()) {
                shell.openPanel("Material");
            }
            // the open scene's name and a * after it (status bar and window title) while the scene
            // differs from the file
            if (project &&
                (scene->dirty() != sceneDirtyShown || sceneFiles.current() != sceneLabelShown)) {
                sceneDirtyShown = scene->dirty();
                sceneLabelShown = sceneFiles.current();
                const std::string label = project->name() + " - " +
                                          (sceneLabelShown.empty() ? "Untitled" : sceneLabelShown) +
                                          (sceneDirtyShown ? " *" : "");
                shell.setProjectName(label);
                window->setTitle("Stokbrot Editor - " + label);
            }
            view.list = scene->renderList();
            const stok::Camera &shownCamera =
                scene->playCamera() ? *scene->playCamera() : editorCamera.camera();
            const glm::mat4 viewProjection = stok::cameraViewProjectionInRect(
                shownCamera, targetWidth, targetHeight, x, y, width, height);
            std::memcpy(view.list.camera.viewProjection, &viewProjection[0][0],
                        sizeof(view.list.camera.viewProjection));
            std::memcpy(view.list.camera.previousViewProjection, &previousViewProjection[0][0],
                        sizeof(view.list.camera.previousViewProjection));
            previousViewProjection = viewProjection;
            const glm::vec3 eye = shownCamera.position;
            view.list.camera.position[0] = eye.x;
            view.list.camera.position[1] = eye.y;
            view.list.camera.position[2] = eye.z;
            scene->tools().setView(viewProjection, eye, glm::vec2(targetWidth, targetHeight));
            if (view.list.lights.empty()) {
                view.list.lights = std::span<const stok::RenderLight>(&defaultSun, 1);
            }
            for (const stok::RenderLight &light :
                 view.list.lights) { // the sky's sun follows the first directional light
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
                // Task 6.5: the click of the last frame: draw the scene as entity ids (never shown)
                // and read the pixel that was clicked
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
                } else if (request->x >= 0 && request->y >= 0 &&
                           static_cast<uint32_t>(request->x) < picture.width &&
                           static_cast<uint32_t>(request->y) < picture.height) {
                    const uint8_t *pixel = picture.pixel(static_cast<uint32_t>(request->x),
                                                         static_cast<uint32_t>(request->y));
                    hit = stok::entityFromPickId(scene->world(),
                                                 static_cast<uint32_t>(pixel[0]) |
                                                     (static_cast<uint32_t>(pixel[1]) << 8) |
                                                     (static_cast<uint32_t>(pixel[2]) << 16));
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
            const std::vector<TemplateInfo> templates =
                listTemplates(options.templatesDir ? *options.templatesDir
                                                   : executableDirectory(argv[0]) / "templates");
            const auto chosen = std::find_if(templates.begin(), templates.end(),
                                             [&](const TemplateInfo &info) { return info.id == DEFAULT_TEMPLATE_ID; });
            std::string error;
            if (chosen == templates.end()) {
                browser.setMessage("The project template is missing next to the editor (templates/default).", true);
            } else if (const CreateProjectResult created = createProjectFromTemplate(
                           *chosen, browserAction.parent, browserAction.name);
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
            sceneFiles.request(
                SceneFiles::Action::CloseProject); // asks first when the scene has unsaved changes
        }
        // tests (--test-do FRAME:ACTION[:ARG]): what a person would click or press, at a frame
        for (const CommandLine::TestAction &test : options.testActions) {
            if (test.frame != renderedFrames) {
                continue;
            }
            std::string error;
            const std::string &what = test.action;
            if (what == "new_scene") {
                sceneFiles.request(SceneFiles::Action::NewScene);
            } else if (what == "open_scene") {
                sceneFiles.request(SceneFiles::Action::OpenScene, test.arg);
            } else if (what == "save_as") {
                if (!sceneFiles.saveAs(test.arg, &error)) {
                    STOK_LOG_ERROR(Editor, "--test-do save_as: {}", error);
                }
            } else if (what == "save") {
                sceneFiles.saveCurrentOrAsk();
            } else if (what == "answer_save") {
                sceneFiles.answerUnsaved(SceneFiles::Answer::Save);
            } else if (what == "answer_discard") {
                sceneFiles.answerUnsaved(SceneFiles::Answer::Discard);
            } else if (what == "answer_cancel") {
                sceneFiles.answerUnsaved(SceneFiles::Answer::Cancel);
            } else if (what == "close") {
                testCloseRequested = true;
            } else if (what == "add_cube" || what == "add_plane" || what == "add_sphere") {
                addPrimitive(what == "add_cube"     ? PrimitiveKind::Cube
                             : what == "add_sphere" ? PrimitiveKind::Sphere
                                                    : PrimitiveKind::Plane);
            } else if (scene && what == "add_preset") {
                // add_preset:<Camera|DirectionalLight|PointLight|SpotLight|Player|Empty>
                static const std::pair<const char *, EntityPreset> presets[] = {
                    {"Empty", EntityPreset::Empty},
                    {"Camera", EntityPreset::Camera},
                    {"DirectionalLight", EntityPreset::DirectionalLight},
                    {"PointLight", EntityPreset::PointLight},
                    {"SpotLight", EntityPreset::SpotLight},
                    {"Player", EntityPreset::Player}};
                for (const auto &[name, kind] : presets) {
                    if (test.arg == name) {
                        scene->editing().select(scene->editing().createPreset(kind));
                    }
                }
            } else if (scene && what == "duplicate") {
                scene->editing().duplicateSelection();
            } else if (scene && what == "delete") {
                scene->editing().destroySelection();
            } else if (scene && what == "undo") {
                scene->editing().undo();
            } else if (scene && what == "select") {
                for (const HierarchyRow &row : scene->editing().rows()) {
                    if (row.label == test.arg) {
                        scene->editing().select(row.entity);
                    }
                }
            } else if (scene && what == "select_add") { // tests (Task 13.6): Ctrl-click in the Hierarchy
                for (const HierarchyRow &row : scene->editing().rows()) {
                    if (row.label == test.arg) {
                        scene->editing().addToSelection(row.entity);
                    }
                }
            } else if (scene && what == "move_selection") { // tests: x,y,z written to Transform.position of every selected entity
                glm::vec3 position(0.0f);
                size_t at = 0;
                for (int axis = 0; axis < 3 && at <= test.arg.size(); ++axis) {
                    const size_t comma = std::min(test.arg.find(',', at), test.arg.size());
                    position[axis] = std::stof(test.arg.substr(at, comma - at));
                    at = comma + 1;
                }
                scene->editing().setFieldOnSelection("Transform", "position", position, &error);
                scene->editing().endGesture();
            } else if (scene && (what == "scale_selection" || what == "create_prefab" || what == "place_prefab" || what == "apply_prefab" ||
                                 what == "unpack_prefab")) { // tests (Task 13.5)
                const auto vec3 = [](const std::string &text) {
                    glm::vec3 value(0.0f);
                    size_t at = 0;
                    for (int axis = 0; axis < 3 && at <= text.size(); ++axis) {
                        const size_t comma = std::min(text.find(',', at), text.size());
                        value[axis] = std::stof(text.substr(at, comma - at));
                        at = comma + 1;
                    }
                    return value;
                };
                SceneEditing &editing = scene->editing();
                if (what == "scale_selection") {
                    editing.setFieldOnSelection("Transform", "scale", vec3(test.arg), &error);
                    editing.endGesture();
                } else if (what == "create_prefab") {
                    editing.createPrefab(editing.selected(), test.arg, &error);
                } else if (what == "place_prefab") { // NAME or NAME@x,y,z
                    const size_t at = test.arg.find('@');
                    editing.placePrefab("project://assets/" + test.arg.substr(0, at) + ".prefab",
                                        at == std::string::npos ? glm::vec3(0.0f) : vec3(test.arg.substr(at + 1)), entt::null, &error);
                } else if (what == "apply_prefab") {
                    editing.applyPrefab(editing.selected(), &error);
                } else {
                    editing.unpackPrefab(editing.selected(), &error);
                }
                if (!error.empty()) {
                    STOK_LOG_ERROR(Editor, "--test-do {}: {}", what, error);
                }
            } else if (scene && what == "copy") { // tests: the clipboard is a string here (no window)
                testClipboard = scene->editing().copySelection();
            } else if (scene && what == "paste") {
                scene->editing().paste(testClipboard, &error);
                if (!error.empty()) {
                    STOK_LOG_ERROR(Editor, "--test-do paste: {}", error);
                }
            } else if (scene && what == "play") {
                scene->play();
            } else if (scene && what == "stop") {
                scene->stop();
            } else if (what == "cvar") { // tests: name=value
                const size_t eq = test.arg.find('=');
                std::string cvarError;
                if (eq == std::string::npos || !cvars.setFromString(test.arg.substr(0, eq), test.arg.substr(eq + 1), stok::CVarLayer::Runtime, &cvarError)) {
                    STOK_LOG_ERROR(Editor, "--test-do cvar: {}", cvarError.empty() ? "expected name=value" : cvarError);
                }
            } else if (what == "touch_code" && project) { // tests: save a file under code/ (a comment line is appended)
                std::ofstream(codeDirectoryOf(project->rootDirectory()) / test.arg, std::ios::app) << "\n// touched by --test-do\n";
            } else if (what == "new_component") { // tests: Code > New Component with this name and no fields (adds the code first, decision 119)
                std::string componentError;
                if (!codeMenu.createComponent(test.arg, {}, &componentError)) {
                    STOK_LOG_ERROR(Editor, "--test-do new_component: {}", componentError);
                }
            } else if (what == "new_ui") { // tests: Assets > Create > UI Document; arg = name:kind (empty, main_menu or hud)
                const size_t colon = test.arg.rfind(':');
                const std::string kindWord = colon == std::string::npos ? "empty" : test.arg.substr(colon + 1);
                const stok::editor::UiKind kind = kindWord == "main_menu" ? stok::editor::UiKind::MainMenu
                                                  : kindWord == "hud"     ? stok::editor::UiKind::Hud
                                                                          : stok::editor::UiKind::Empty;
                std::string uiError;
                if (!createUiDocumentHere(test.arg.substr(0, colon), kind, &uiError)) {
                    STOK_LOG_ERROR(Editor, "--test-do new_ui: {}", uiError);
                }
            } else if (scene && what == "new_material") { // tests (Task 13.7): Assets > Create > Material; arg = name
                std::string materialError;
                if (!scene->materialEditor().create(test.arg, &materialError)) {
                    STOK_LOG_ERROR(Editor, "--test-do new_material: {}", materialError);
                }
            } else if (scene && what == "material_color") { // arg = r,g,b,a (linear): the colour picker
                float c[4] = {1, 1, 1, 1};
                const char *cursor = test.arg.c_str();
                for (float &channel : c) {
                    char *end = nullptr;
                    channel = std::strtof(cursor, &end);
                    cursor = *end == ',' ? end + 1 : end;
                }
                if (!scene->materialEditor().setBaseColor(c[0], c[1], c[2], c[3])) {
                    STOK_LOG_ERROR(Editor, "--test-do material_color: no material open");
                }
            } else if (scene && what == "material_texture") { // arg = project://assets/... of a texture: the base colour slot picker
                const stok::AssetRecord *texture = scene->assetBrowser().database().findByPath(test.arg);
                if (texture == nullptr || !scene->materialEditor().setTexture(stok::MaterialTexture::BaseColor, texture->guid)) {
                    STOK_LOG_ERROR(Editor, "--test-do material_texture: '{}' is not a cooked texture or no material is open", test.arg);
                }
            } else if (scene && what == "material_undo") {
                scene->materialEditor().undo();
            } else if (scene && what == "material_redo") {
                scene->materialEditor().redo();
            } else if (scene && what == "assign_material") { // the drop on the viewport; arg = entity label:project://assets/... of a cooked material
                const size_t colon = test.arg.find(':');
                const stok::AssetRecord *material = colon == std::string::npos ? nullptr : scene->assetBrowser().database().findByPath(test.arg.substr(colon + 1));
                bool done = false;
                std::string assignError = "no such entity or material";
                if (material != nullptr) {
                    for (const auto &row : scene->editing().rows()) {
                        if (row.label == test.arg.substr(0, colon)) {
                            done = scene->tools().assignMaterial(row.entity, material->guid, &assignError);
                        }
                    }
                }
                if (!done) {
                    STOK_LOG_ERROR(Editor, "--test-do assign_material: {}", assignError);
                }
            } else if (what == "play_in_player") {
                launchPlayer();
            } else if (what == "export") {
                startExport(test.arg);
            } else {
                STOK_LOG_ERROR(Editor, "--test-do: unknown action '{}'", what);
            }
        }
        playerProcess.poll();
        exportProcess.poll();
        codeMenu.setAutoBuild(std::get<bool>(cvars.info("editor.code.auto_build")->value));
        codeMenu.pollSources(std::chrono::steady_clock::now());
        codeMenu.poll();
        if (codeMenu.takeBuildSucceeded()) {
            moduleReloadPending = true;
        }
        if (moduleReloadPending && scene && project && scene->playState() == EditorScene::PlayState::Stopped) {
            STOK_PROFILE_ZONE("editor module reload");
            moduleReloadPending = false;
            std::string reloadError;
            bool reloaded = false;
            if (moduleHost) {
                reloaded = moduleHost->reload(scene->types(), scene->world(), &reloadError);
            } else {
                const fs::path file = stok::findGameModuleFile(*project, {executableDirectory(argv[0])});
                if (!file.empty() && fs::exists(file)) {
                    moduleHost = std::make_unique<stok::GameModuleHost>(file, userDir / "module_shadow" / std::to_string(++moduleHostSerial));
                    reloaded = moduleHost->load(scene->types(), scene->world(), &reloadError);
                    if (!reloaded) {
                        moduleHost.reset();
                    }
                } else {
                    reloadError = "the build did not produce the module named in settings.gameModule";
                }
            }
            saveNotice = reloaded ? "Build finished, module reloaded." : "Build finished, but the module did not load: " + reloadError;
            saveNoticeIsError = !reloaded;
            saveNoticeTime = std::chrono::steady_clock::now();
        }
        if (exportWasRunning && !exportProcess.running()) {
            exportWasRunning = false;
            const bool ok = exportProcess.lastExitCode() == 0;
            if (!ok) {
                ++exportFailures;
            }
            saveNotice = ok ? "Export finished: see the Console for the folder and the .zip"
                            : "Export failed (exit code " + std::to_string(exportProcess.lastExitCode()) + "): see the Console";
            saveNoticeIsError = !ok;
            saveNoticeTime = std::chrono::steady_clock::now();
        }
        for (auto &queued : std::exchange(queuedActions, {})) {
            performNow(queued.first, queued.second);
        }
        // tests: what a person would click, at a frame (the Cancel button, File > Close Project,
        // opening another project from the start screen)
        if (options.testCancelCookFrame && renderedFrames == *options.testCancelCookFrame &&
            autoCooker) {
            autoCooker->cancel();
        }
        if (options.testCloseProjectFrame && renderedFrames == *options.testCloseProjectFrame &&
            project) {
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
        const double frameMs =
            std::chrono::duration<double, std::milli>(Clock::now() - frameStart).count();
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
        if (!renderer->readLastCapture(&picture, &error) ||
            !stok::writePng(*options.screenshot, picture, &error)) {
            STOK_LOG_ERROR(Editor, "cannot save the screenshot: {}", error);
            return finish(EXIT_RUNTIME_FAILURE);
        }
        STOK_LOG_INFO(Editor, "screenshot {}x{} saved to {}", picture.width, picture.height,
                      options.screenshot->string());
    }
    std::printf("stok_editor: ran %lld frame(s)\n", static_cast<long long>(renderedFrames));
    return finish(EXIT_OK);
}
