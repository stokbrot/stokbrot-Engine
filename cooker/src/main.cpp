#include "cook.hpp"
#include "cooker_log.hpp"
#include "export.hpp"
#include "stok/asset/asset_database.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/project.hpp"
#include "stok/core/version.hpp"
#include "stok/core/vfs.hpp"

#include <nlohmann/json.hpp>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <variant>

namespace {

// Exit codes: 0 success, 1 the scan found errors (duplicate GUIDs, invalid .meta files, I/O errors) or an asset failed to cook,
// 2 bad usage or project.
constexpr int EXIT_OK = 0;
constexpr int EXIT_SCAN_ERRORS = 1;
constexpr int EXIT_USAGE = 2;

void printUsage() {
    std::fprintf(stderr,
                 "usage: stok_cooker scan --project <folder or .stokproj> [--fix]\n"
                 "  scan   lists the assets under project://assets as a JSON report on stdout.\n"
                 "         --fix writes a <file>.meta (new GUID) for every source file that has none;\n"
                 "         existing .meta files are never changed.\n"
                 "       stok_cooker cook --project <folder or .stokproj> [--only <guid>] [--force] [--fast] [--progress-file <file>]\n"
                 "  cook   --fast: editor quality, textures at most 512 px per side (much quicker; the file records it, a normal cook replaces it).\n"
                 "         --progress-file appends one JSON object per line: {\"event\":\"begin|asset|texture\", ...} while it works.\n"
                 "       stok_cooker export --project <folder or .stokproj> --out <folder> [--bin <folder>] [--zip]\n"
                 "       stok_cooker pack --project <folder or .stokproj> --out <file.stokpak> [--engine <engine_assets folder>]\n"
                 "  pack   cooks the project and packs everything a game reads (runtime folders, cooked assets, --engine folder) into one archive.\n"
                 "  export cooks the project and copies the player (from --bin, default the cooker's own folder), DLLs (with the MSVC runtime), the game module and\n"
                 "         <name>.stokproj + <name>.stokpak (engine assets, runtime files, cooked assets) into <folder>; the exe there starts without arguments.\n"
                 "         --zip also writes <folder>.zip.\n");
}

int runScan(int argc, char **argv) {
    STOK_PROFILE_ZONE("cooker scan");
    const char *projectArgument = nullptr;
    bool fix = false;
    for (int i = 2; i < argc; ++i) {
        if (std::strcmp(argv[i], "--project") == 0 && i + 1 < argc) {
            projectArgument = argv[++i];
        } else if (std::strcmp(argv[i], "--fix") == 0) {
            fix = true;
        } else {
            std::fprintf(stderr, "stok_cooker: unknown argument '%s'\n", argv[i]);
            printUsage();
            return EXIT_USAGE;
        }
    }
    if (projectArgument == nullptr) {
        std::fprintf(stderr, "stok_cooker: scan needs --project\n");
        printUsage();
        return EXIT_USAGE;
    }

    const stok::ProjectLoadResult loaded = stok::Project::load(projectArgument);
    if (!loaded.project) {
        std::fprintf(stderr, "stok_cooker: %s\n", loaded.error.c_str());
        return EXIT_USAGE;
    }

    // stdout carries only the report: the log goes quiet, warnings and errors are in the report itself.
    stok::logSetConsoleEnabled(false);

    stok::Vfs vfs;
    std::string error;
    if (!vfs.mountFolder("project", loaded.project->rootDirectory(), 0, true, &error)) {
        std::fprintf(stderr, "stok_cooker: cannot mount the project: %s\n", error.c_str());
        return EXIT_USAGE;
    }

    stok::AssetDatabase database;
    const stok::ScanReport &report = database.scan(vfs, "project://assets", fix);
    std::fputs(report.toJson().c_str(), stdout);
    return report.ok() ? EXIT_OK : EXIT_SCAN_ERRORS;
}

int runCook(int argc, char **argv) {
    STOK_PROFILE_ZONE("cooker cook");
    const char *projectArgument = nullptr;
    std::optional<stok::Guid> only;
    bool force = false;
    stok::CookOptions options;
    const char *progressFile = nullptr;
    for (int i = 2; i < argc; ++i) {
        if (std::strcmp(argv[i], "--project") == 0 && i + 1 < argc) {
            projectArgument = argv[++i];
        } else if (std::strcmp(argv[i], "--fast") == 0) {
            options.fast = true;
        } else if (std::strcmp(argv[i], "--progress-file") == 0 && i + 1 < argc) {
            progressFile = argv[++i];
        } else if (std::strcmp(argv[i], "--workers") == 0 && i + 1 < argc) {
            options.workers = static_cast<uint32_t>(std::atoi(argv[++i]));
        } else if (std::strcmp(argv[i], "--test-delay-ms") == 0 && i + 1 < argc) {
            options.testDelayMs = static_cast<uint32_t>(std::atoi(argv[++i]));
        } else if (std::strcmp(argv[i], "--only") == 0 && i + 1 < argc) {
            only = stok::Guid::parse(argv[++i]);
            if (!only) {
                std::fprintf(stderr, "stok_cooker: '%s' is not a valid guid\n", argv[i]);
                return EXIT_USAGE;
            }
        } else if (std::strcmp(argv[i], "--force") == 0) {
            force = true;
        } else {
            std::fprintf(stderr, "stok_cooker: unknown argument '%s'\n", argv[i]);
            printUsage();
            return EXIT_USAGE;
        }
    }
    if (projectArgument == nullptr) {
        std::fprintf(stderr, "stok_cooker: cook needs --project\n");
        printUsage();
        return EXIT_USAGE;
    }

    const stok::ProjectLoadResult loaded = stok::Project::load(projectArgument);
    if (!loaded.project) {
        std::fprintf(stderr, "stok_cooker: %s\n", loaded.error.c_str());
        return EXIT_USAGE;
    }
    stok::logSetConsoleEnabled(false);

    stok::Vfs vfs;
    std::string error;
    if (!vfs.mountFolder("project", loaded.project->rootDirectory(), 0, false, &error)
        || !vfs.mountFolder("cache", loaded.project->rootDirectory() / ".cache", 0, true, &error)) {
        std::fprintf(stderr, "stok_cooker: cannot mount the project: %s\n", error.c_str());
        return EXIT_USAGE;
    }

    stok::AssetDatabase database;
    const stok::ScanReport &scan = database.scan(vfs, "project://assets", false);
    if (!scan.ok()) {
        std::fputs(scan.toJson().c_str(), stdout);
        std::fprintf(stderr, "stok_cooker: the project has asset errors (see the scan report above); nothing was cooked\n");
        return EXIT_SCAN_ERRORS;
    }
    options.only = only;
    options.force = force;
    std::ofstream progressStream;
    std::ofstream *progress = nullptr;
    if (progressFile != nullptr) {
        progressStream.open(progressFile, std::ios::binary | std::ios::trunc);
        progress = &progressStream;
    }
    if (progress != nullptr && *progress) {
        options.progress = [progress](const stok::CookProgress &event) {
            nlohmann::json line;
            switch (event.event) {
            case stok::CookProgress::Event::Begin: line = {{"event", "begin"}, {"total", event.total}}; break;
            case stok::CookProgress::Event::Asset:
                line = {{"event", "asset"}, {"index", event.index}, {"total", event.total}, {"textures", event.textures}, {"path", event.path}};
                break;
            case stok::CookProgress::Event::Texture:
                line = {{"event", "texture"}, {"index", event.index}, {"total", event.total}, {"done", event.done}, {"textures", event.textures}, {"path", event.path}};
                break;
            }
            const std::string text = line.dump() + "\n";
            progress->write(text.data(), static_cast<std::streamsize>(text.size()));
            progress->flush();
        };
    }
    const stok::CookReport report = stok::cookAssets(vfs, database, options);
    if (progress != nullptr) {
        *progress << "{\"event\":\"end\"}\n";
        progress->close();
    }
    std::fputs(report.toJson().c_str(), stdout);
    return report.ok() ? EXIT_OK : EXIT_SCAN_ERRORS;
}

// Task 12.1a: the cook step of export and pack. Returns -1 when all went well, else the exit code.
int cookForShipping(const stok::Project &project) {
    stok::logSetConsoleEnabled(false);
    stok::Vfs vfs;
    std::string error;
    if (!vfs.mountFolder("project", project.rootDirectory(), 0, false, &error)
        || !vfs.mountFolder("cache", project.rootDirectory() / ".cache", 0, true, &error)) {
        std::fprintf(stderr, "stok_cooker: cannot mount the project: %s\n", error.c_str());
        return EXIT_USAGE;
    }
    stok::AssetDatabase database;
    const stok::ScanReport &scan = database.scan(vfs, "project://assets", false);
    if (!scan.ok()) {
        std::fputs(scan.toJson().c_str(), stdout);
        std::fprintf(stderr, "stok_cooker: the project has asset errors; nothing was written\n");
        return EXIT_SCAN_ERRORS;
    }
    const stok::CookReport cooked = stok::cookAssets(vfs, database, std::nullopt, false);
    if (!cooked.ok()) {
        std::fputs(cooked.toJson().c_str(), stdout);
        return EXIT_SCAN_ERRORS;
    }
    return -1;
}

int runPack(int argc, char **argv) {
    STOK_PROFILE_ZONE("cooker pack");
    namespace fs = std::filesystem;
    const char *projectArgument = nullptr;
    const char *outArgument = nullptr;
    std::optional<fs::path> engineAssets;
    for (int i = 2; i < argc; ++i) {
        if (std::strcmp(argv[i], "--project") == 0 && i + 1 < argc) {
            projectArgument = argv[++i];
        } else if (std::strcmp(argv[i], "--out") == 0 && i + 1 < argc) {
            outArgument = argv[++i];
        } else if (std::strcmp(argv[i], "--engine") == 0 && i + 1 < argc) {
            engineAssets = fs::path(argv[++i]);
        } else {
            std::fprintf(stderr, "stok_cooker: unknown argument '%s'\n", argv[i]);
            printUsage();
            return EXIT_USAGE;
        }
    }
    if (projectArgument == nullptr || outArgument == nullptr) {
        std::fprintf(stderr, "stok_cooker: pack needs --project and --out\n");
        printUsage();
        return EXIT_USAGE;
    }
    const stok::ProjectLoadResult loaded = stok::Project::load(projectArgument);
    if (!loaded.project) {
        std::fprintf(stderr, "stok_cooker: %s\n", loaded.error.c_str());
        return EXIT_USAGE;
    }
    if (const int code = cookForShipping(*loaded.project); code >= 0) {
        return code;
    }
    const stok::PackResult result = stok::packProject(loaded.project->rootDirectory(), engineAssets.value_or(fs::path()), fs::absolute(outArgument));
    if (!result.ok) {
        std::fprintf(stderr, "stok_cooker: pack failed: %s\n", result.error.c_str());
        return EXIT_SCAN_ERRORS;
    }
    std::printf("packed %d files (%.1f MB) into %s\n", result.files, static_cast<double>(result.bytes) / (1024.0 * 1024.0), outArgument);
    return EXIT_OK;
}

int runExport(int argc, char **argv) {
    STOK_PROFILE_ZONE("cooker export");
    namespace fs = std::filesystem;
    const char *projectArgument = nullptr;
    const char *outArgument = nullptr;
    std::optional<fs::path> bin;
    bool zip = false;
    for (int i = 2; i < argc; ++i) {
        if (std::strcmp(argv[i], "--project") == 0 && i + 1 < argc) {
            projectArgument = argv[++i];
        } else if (std::strcmp(argv[i], "--out") == 0 && i + 1 < argc) {
            outArgument = argv[++i];
        } else if (std::strcmp(argv[i], "--zip") == 0) {
            zip = true;
        } else if (std::strcmp(argv[i], "--bin") == 0 && i + 1 < argc) {
            bin = fs::path(argv[++i]);
        } else {
            std::fprintf(stderr, "stok_cooker: unknown argument '%s'\n", argv[i]);
            printUsage();
            return EXIT_USAGE;
        }
    }
    if (projectArgument == nullptr || outArgument == nullptr) {
        std::fprintf(stderr, "stok_cooker: export needs --project and --out\n");
        printUsage();
        return EXIT_USAGE;
    }
    const stok::ProjectLoadResult loaded = stok::Project::load(projectArgument);
    if (!loaded.project) {
        std::fprintf(stderr, "stok_cooker: %s\n", loaded.error.c_str());
        return EXIT_USAGE;
    }
    if (const int code = cookForShipping(*loaded.project); code >= 0) {
        return code;
    }

    std::string moduleName;
    if (const auto setting = loaded.project->setting("gameModule")) {
        if (const std::string *name = std::get_if<std::string>(&*setting)) {
            moduleName = *name;
        }
    }
    const fs::path binDir = bin ? *bin : fs::absolute(argv[0]).parent_path();
    if (!moduleName.empty() && !fs::exists(binDir / (moduleName + ".dll"))) {
        // a new project owns only the empty scaffold module.cpp: nothing to ship, so an unbuilt module is no reason to refuse the export
        bool hasComponentSources = false;
        std::error_code sourceError;
        for (const fs::directory_entry &entry : fs::directory_iterator(loaded.project->rootDirectory() / "code" / "src", sourceError)) {
            hasComponentSources = hasComponentSources || (entry.path().extension() == ".cpp" && entry.path().filename() != "module.cpp");
        }
        if (!hasComponentSources) {
            std::fprintf(stderr, "stok_cooker: warning: the game module %s is not built and has no components; exporting without it\n", moduleName.c_str());
            moduleName.clear();
        }
    }
    const stok::ExportResult result = stok::exportProject(loaded.project->rootDirectory(), moduleName, binDir, fs::absolute(outArgument), zip);
    if (!result.ok) {
        std::fprintf(stderr, "stok_cooker: export failed: %s\n", result.error.c_str());
        return EXIT_SCAN_ERRORS;
    }
    for (const std::string &warning : result.warnings) {
        std::fprintf(stderr, "stok_cooker: warning: %s\n", warning.c_str());
    }
    if (!result.zipFile.empty()) {
        std::printf("zip: %s\n", result.zipFile.c_str());
    }
    std::printf("exported %d files (%.1f MB) to %s\n", result.files, static_cast<double>(result.bytes) / (1024.0 * 1024.0), outArgument);
    return EXIT_OK;
}

} // namespace

int main(int argc, char **argv) {
    if (argc < 2) {
        std::printf("stok_cooker: Stokbrot Engine %s\n", stok::engineVersion());
        printUsage();
        return EXIT_OK;
    }
    if (std::strcmp(argv[1], "scan") == 0) {
        return runScan(argc, argv);
    }
    if (std::strcmp(argv[1], "cook") == 0) {
        return runCook(argc, argv);
    }
    if (std::strcmp(argv[1], "pack") == 0) {
        return runPack(argc, argv);
    }
    if (std::strcmp(argv[1], "export") == 0) {
        return runExport(argc, argv);
    }
    std::fprintf(stderr, "stok_cooker: unknown command '%s'\n", argv[1]);
    printUsage();
    return EXIT_USAGE;
}
