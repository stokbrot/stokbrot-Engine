#include "cook.hpp"
#include "cooker_log.hpp"
#include "stok/asset/asset_database.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/project.hpp"
#include "stok/core/version.hpp"
#include "stok/core/vfs.hpp"

#include <cstdio>
#include <cstring>
#include <optional>
#include <string>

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
                 "         existing .meta files are never changed.\n");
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
    for (int i = 2; i < argc; ++i) {
        if (std::strcmp(argv[i], "--project") == 0 && i + 1 < argc) {
            projectArgument = argv[++i];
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
    const stok::CookReport report = stok::cookAssets(vfs, database, only, force);
    std::fputs(report.toJson().c_str(), stdout);
    return report.ok() ? EXIT_OK : EXIT_SCAN_ERRORS;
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
    std::fprintf(stderr, "stok_cooker: unknown command '%s'\n", argv[1]);
    printUsage();
    return EXIT_USAGE;
}
