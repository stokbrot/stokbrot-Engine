#include "lightmap_bake_run.hpp"

#include "exit_codes.hpp"
#include "stok/core/cvar.hpp"
#include "stok/core/frame_stats.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/project.hpp"
#include "stok/core/vfs.hpp"
#include "stok/gpu/gpu_device.hpp"
#include "stok/render/lightmap_baker.hpp"
#include "stok/render/renderer.hpp"
#include "stok/runtime/lightmap_bake.hpp"
#include "stok/scene/reflection.hpp"
#include "stok/scene/serialization.hpp"
#include "stok/scene/transform.hpp"
#include "stok/scene/world.hpp"

#include <cstdio>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>

#if defined(_WIN32)
#include <windows.h>
#endif

namespace fs = std::filesystem;

STOK_DEFINE_LOG_CATEGORY(LightmapRun, "lightmap")

namespace stok::player {

namespace {

fs::path exeDirectory(const char *argv0) {
#if defined(_WIN32)
    wchar_t buffer[MAX_PATH * 4];
    const DWORD length = GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
    if (length > 0 && length < std::size(buffer)) {
        return fs::path(std::wstring(buffer, length)).parent_path();
    }
#endif
    return fs::absolute(argv0).parent_path();
}

} // namespace

int runLightmapBake(const CommandLine &options, const char *argv0) {
    STOK_PROFILE_ZONE("lightmap bake run");
    FrameStats stats;
    stats.setRunValue("headless", true);
    stats.setRunValue("lightmapBake", true);
    stats.setRunValue("seed", static_cast<int64_t>(options.seed));
    CVarRegistry &cvars = CVarRegistry::global();
    Vfs vfs;
    int exitCode = EXIT_OK;
    std::string error;

    auto writeStats = [&](int code) {
        stats.setRunValue("exitCode", static_cast<int64_t>(code));
        const LogCounts logged = logCounts();
        stats.setCounter("log.warnings", logged.warnings);
        stats.setCounter("log.errors", logged.errors);
        logFlush();
        std::fflush(stdout);
        if (options.stats) {
            std::string statsError;
            std::optional<fs::path> path = *options.stats;
            if (options.stats->string().find("://") != std::string::npos) {
                path = vfs.resolveToDisk(options.stats->string(), true, &statsError);
            }
            if (!path || !stats.writeJson(*path, &statsError)) {
                STOK_LOG_ERROR(LightmapRun, "cannot write stats: {}", statsError);
                return code == EXIT_OK ? static_cast<int>(EXIT_RUNTIME_FAILURE) : code;
            }
        }
        return code;
    };

    registerCoreCVars(cvars);
    registerGpuCVars(cvars);
    registerRenderCVars(cvars);
    registerLightmapCVars(cvars);
    for (const std::string &assignment : options.set) {
        const size_t equals = assignment.find('=');
        if (!cvars.setFromString(assignment.substr(0, equals), assignment.substr(equals + 1), CVarLayer::Runtime, &error)) {
            STOK_LOG_ERROR(LightmapRun, "--set {}: {}", assignment, error);
            return writeStats(EXIT_USAGE);
        }
    }
    if (!options.project) {
        STOK_LOG_ERROR(LightmapRun, "--bake-lightmaps needs --project");
        return writeStats(EXIT_USAGE);
    }
    ProjectLoadResult loaded = Project::load(*options.project);
    if (!loaded.project) {
        STOK_LOG_ERROR(LightmapRun, "cannot open project: {}", loaded.error);
        return writeStats(EXIT_INPUT_FILE);
    }
    const Project &project = *loaded.project;
    const fs::path root = fs::absolute(project.rootDirectory());
    const fs::path userDir = options.userDir ? *options.userDir : (fs::temp_directory_path() / "stok_lightmap_bake_user");
    vfs.mountFolder("engine", exeDirectory(argv0) / "engine_assets", 0, false, &error);
    vfs.mountFolder("project", root, 0, false, &error);
    vfs.mountFolder("user", userDir, 0, true, &error);
    vfs.mountFolder("cache", root / ".cache", 0, true, &error);

    fs::path scenePath = options.scene ? *options.scene : root / project.startScene();
    if (!fs::exists(scenePath)) {
        STOK_LOG_ERROR(LightmapRun, "the scene {} does not exist", scenePath.string());
        return writeStats(EXIT_INPUT_FILE);
    }
    scenePath = fs::absolute(scenePath);

    World world;
    TypeRegistry registry;
    registerBuiltinComponents(registry);
    if (!loadSceneFromFile(world, registry, scenePath, {}, nullptr, &error)) {
        STOK_LOG_ERROR(LightmapRun, "cannot load the scene: {}", error);
        return writeStats(EXIT_INPUT_FILE);
    }
    updateTransforms(world);

    {
        std::unique_ptr<GpuDevice> gpu = GpuDevice::create({.appName = "Stokbrot lightmap baker",
                                                            .validation = std::get<bool>(cvars.info("gpu.validation")->value),
                                                            .syncValidation = std::get<bool>(cvars.info("gpu.sync_validation")->value),
                                                            .rayQuery = true,
                                                            .forceNoRayQuery = options.forceNoRayQuery},
                                                           &error);
        if (!gpu) {
            STOK_LOG_ERROR(LightmapRun, "cannot create the GPU device: {}", error);
            return writeStats(EXIT_RUNTIME_FAILURE);
        }
        stats.setRunValue("gpu.device", gpu->info().name);
        stats.setRunValue("gpu.rayQuery", gpu->info().rayQuery);
        if (!gpu->info().rayQuery) {
            STOK_LOG_ERROR(LightmapRun, "this GPU cannot bake lightmaps: VK_KHR_acceleration_structure and VK_KHR_ray_query are not available{}",
                           options.forceNoRayQuery ? " (--force-no-ray-query)" : "");
            std::fprintf(stderr, "stok_player: --bake-lightmaps needs ray query support (VK_KHR_acceleration_structure + VK_KHR_ray_query); this device has none\n");
            exitCode = EXIT_NOT_AVAILABLE;
        } else {
            SceneLightmapBakeOptions bake;
            bake.projectRoot = root;
            bake.scenePath = scenePath;
            bake.cookerPath = exeDirectory(argv0) / "stok_cooker.exe";
            bake.settings.samples = static_cast<uint32_t>(std::get<int64_t>(cvars.info("lightmap.bake.samples")->value));
            bake.settings.bounces = static_cast<uint32_t>(std::get<int64_t>(cvars.info("lightmap.bake.bounces")->value));
            bake.settings.seed = static_cast<uint32_t>(std::get<int64_t>(cvars.info("lightmap.bake.seed")->value));
            bake.settings.maxAtlasSize = static_cast<uint32_t>(std::get<int64_t>(cvars.info("lightmap.bake.atlas_size")->value));
            bake.settings.denoise = std::get<bool>(cvars.info("lightmap.bake.denoise")->value);
            bake.texelDensity = std::get<double>(cvars.info("lightmap.bake.texel_density")->value);
            std::string hdriPath;
            parseEnvironment(std::get<std::string>(cvars.info("render.environment")->value), &bake.environment, &hdriPath, nullptr);
            parseVec3(std::get<std::string>(cvars.info("render.environment.sun")->value), bake.environment.sunDirection, nullptr);
            bake.environment.intensity = static_cast<float>(std::get<double>(cvars.info("render.environment.intensity")->value));
            SceneLightmapBakeReport report;
            if (!bakeSceneLightmaps(*gpu, vfs, world, bake, &report, &error)) {
                STOK_LOG_ERROR(LightmapRun, "bake failed: {}", error);
                exitCode = EXIT_RUNTIME_FAILURE;
            } else {
                publishLightmapStats(report.stats, stats);
                stats.setCounter("lightmaps.renderers", report.bakedRenderers);
                stats.setCounter("lightmaps.occluders", report.occluders);
                stats.setCounter("lightmaps.lights", report.lights);
                const fs::path output = options.saveScene ? *options.saveScene : scenePath;
                if (!saveSceneToFile(world, registry, output, &error)) {
                    STOK_LOG_ERROR(LightmapRun, "cannot save the scene: {}", error);
                    exitCode = EXIT_RUNTIME_FAILURE;
                } else {
                    std::printf("stok_player: baked %lld texels into %lld atlas(es) in %.0f ms; scene saved to %s\n",
                                static_cast<long long>(report.stats.texels), static_cast<long long>(report.stats.atlases), report.stats.totalMs,
                                output.string().c_str());
                }
            }
        }
        gpu->reportStats(stats);
    }
    const GpuValidationCounts validation = gpuValidationCounts();
    stats.setCounter("gpu.validation.errors", validation.errors);
    stats.setCounter("gpu.validation.warnings", validation.warnings);
    return writeStats(exitCode);
}

} // namespace stok::player
