#include "export.hpp"

#include "stok/core/pak.hpp"
#include "stok/core/profile.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <array>
#include <cstdlib>
#include <vector>
#include <fstream>
#include <string_view>

namespace stok {

namespace fs = std::filesystem;

namespace {

// Folders of a project that a running game reads; assets/ (sources) and code/ stay behind, the cooked result is in .cache/cooked
constexpr std::array<std::string_view, 8> PROJECT_FOLDERS = {"data", "ui", "config", "scenes", "sounds", "anim", "particles", "loc"};

// Test modules and other game modules sit in the same bin folder as the engine DLLs
bool skipLibrary(const std::string &stem, const std::string &moduleName) {
    if (stem == moduleName) {
        return false;
    }
    return stem.starts_with("stok_probe") || stem.starts_with("stok_reload") || stem.starts_with("fps_game") || stem.starts_with("stok_test");
}

// The MSVC runtime next to the exe, so a clean PC needs no redistributable (the engine is built with /MD). The folder comes from the
// developer shell (VCToolsRedistDir); System32 is the fallback.
void copyRuntimeLibraries(const fs::path &outDir, std::vector<std::string> &warnings) {
    constexpr std::array<std::string_view, 7> NAMES = {"vcruntime140.dll", "vcruntime140_1.dll", "msvcp140.dll",
                                                        "msvcp140_1.dll",   "msvcp140_2.dll",     "msvcp140_atomic_wait.dll",
                                                        "concrt140.dll"};
    std::vector<fs::path> folders;
#if defined(_WIN32)
    char *redist = nullptr;
    size_t size = 0;
    if (_dupenv_s(&redist, &size, "VCToolsRedistDir") == 0 && redist != nullptr) {
        std::error_code ec;
        for (const fs::directory_entry &entry : fs::directory_iterator(fs::path(redist) / "x64", ec)) {
            if (entry.is_directory() && entry.path().filename().string().ends_with(".CRT")) {
                folders.push_back(entry.path());
            }
        }
        std::free(redist);
    }
    char *windir = nullptr;
    if (_dupenv_s(&windir, &size, "SystemRoot") == 0 && windir != nullptr) {
        folders.push_back(fs::path(windir) / "System32");
        std::free(windir);
    }
#endif
    for (const fs::path &folder : folders) {
        std::error_code ec;
        if (!fs::exists(folder / "vcruntime140.dll", ec)) {
            continue;
        }
        for (const std::string_view name : NAMES) {
            if (fs::exists(folder / name, ec)) {
                fs::copy_file(folder / name, outDir / name, fs::copy_options::overwrite_existing, ec);
            }
        }
        return;
    }
    warnings.push_back("the MSVC runtime DLLs were not found (run the cooker from a VS developer shell): the game needs the Visual C++ redistributable");
}

// Windows ships tar.exe (bsdtar), which writes .zip with -a
bool zipFolder(const fs::path &folder, const fs::path &zip, std::vector<std::string> &warnings) {
#if defined(_WIN32)
    // the system's bsdtar by full path: a GNU tar earlier on PATH (Git for Windows) cannot write zip files
    wchar_t windir[MAX_PATH] = {};
    GetWindowsDirectoryW(windir, MAX_PATH);
    const std::wstring tar = (fs::path(windir) / "System32" / "tar.exe").wstring();
    const std::wstring command = L"\"\"" + tar + L"\" -a -c -f \"" + zip.wstring() + L"\" -C \"" + folder.wstring() + L"\" .\"";
    if (_wsystem(command.c_str()) == 0 && fs::exists(zip)) {
        return true;
    }
#endif
    warnings.push_back("could not write " + zip.string() + " (tar.exe missing or failed); the folder is complete");
    return false;
}

} // namespace

PackResult packProject(const fs::path &projectRoot, const fs::path &engineAssets, const fs::path &outPak) {
    STOK_PROFILE_ZONE("cooker pack");
    PackResult result;
    PakWriter writer;
    std::string error;
    if (!fs::is_directory(projectRoot / ".cache" / "cooked")) {
        result.error = "the project has no cooked assets (.cache/cooked)";
        return result;
    }
    if (!writer.begin(outPak, &error)) {
        result.error = error;
        return result;
    }
    // adds every file below `folder` as `<prefix>/<relative path>`
    auto addTree = [&](const fs::path &folder, const std::string &prefix) {
        std::error_code ec;
        for (const fs::directory_entry &entry : fs::recursive_directory_iterator(folder, ec)) {
            if (!entry.is_regular_file()) {
                continue;
            }
            const std::string relative = entry.path().lexically_relative(folder).generic_string();
            if (!writer.addFile(prefix + relative, entry.path(), &error)) {
                return false;
            }
            ++result.files;
        }
        if (ec) {
            error = "cannot read " + folder.string() + ": " + ec.message();
        }
        return !ec;
    };
    for (const std::string_view folder : PROJECT_FOLDERS) {
        if (fs::is_directory(projectRoot / folder) && !addTree(projectRoot / folder, "project://" + std::string(folder) + "/")) {
            result.error = error;
            return result;
        }
    }
    if (!addTree(projectRoot / ".cache" / "cooked", "cache://cooked/") || (!engineAssets.empty() && !addTree(engineAssets, "engine://"))) {
        result.error = error;
        return result;
    }
    if (!writer.finish(&error)) {
        result.error = error;
        return result;
    }
    std::error_code ec;
    result.bytes = fs::file_size(outPak, ec);
    result.ok = true;
    return result;
}

ExportResult exportProject(const fs::path &projectRoot, const std::string &moduleName, const fs::path &binDir, const fs::path &outDir, bool makeZip) {
    STOK_PROFILE_ZONE("cooker export");
    ExportResult result;
    std::error_code ec;
    auto fail = [&](std::string message) {
        result.error = std::move(message);
        return result;
    };
    auto copyFile = [&](const fs::path &from, const fs::path &to) {
        fs::create_directories(to.parent_path(), ec);
        fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
        if (ec) {
            return false;
        }
        ++result.files;
        result.bytes += fs::file_size(to, ec);
        return true;
    };
    auto copyTree = [&](const fs::path &from, const fs::path &to) {
        for (const fs::directory_entry &entry : fs::recursive_directory_iterator(from, ec)) {
            if (entry.is_regular_file() && !copyFile(entry.path(), to / fs::relative(entry.path(), from))) {
                return false;
            }
        }
        return !ec;
    };

    if (fs::exists(outDir) && !fs::is_empty(outDir, ec)) {
        return fail("the output folder exists and is not empty: " + outDir.string());
    }
    const fs::path player = binDir / "stok_player.exe";
    if (!fs::exists(player)) {
        return fail("no stok_player.exe in " + binDir.string() + " (run the cooker from a release build folder, or pass --bin)");
    }
    if (!copyFile(player, outDir / "stok_player.exe")) {
        return fail("cannot copy the player: " + ec.message());
    }
    for (const fs::directory_entry &entry : fs::directory_iterator(binDir, ec)) {
        if (entry.path().extension() == ".dll" && !skipLibrary(entry.path().stem().string(), moduleName)
            && !copyFile(entry.path(), outDir / entry.path().filename())) {
            return fail("cannot copy " + entry.path().string() + ": " + ec.message());
        }
    }
    if (!moduleName.empty() && !fs::exists(outDir / (moduleName + ".dll"))) {
        return fail("the game module " + moduleName + ".dll is not in " + binDir.string());
    }
    copyRuntimeLibraries(outDir, result.warnings);

    // the project file stays loose; everything else the game reads goes into <name>.stokpak (engine assets included)
    const fs::path game = outDir / "game";
    std::string projectName;
    for (const fs::directory_entry &entry : fs::directory_iterator(projectRoot, ec)) {
        if (entry.is_regular_file() && entry.path().extension() == ".stokproj") {
            if (!copyFile(entry.path(), game / entry.path().filename())) {
                return fail("cannot copy the project file: " + ec.message());
            }
            projectName = entry.path().stem().string();
        }
    }
    if (projectName.empty()) {
        return fail("the project folder has no .stokproj file");
    }
    const PackResult packed = packProject(projectRoot, binDir / "engine_assets", game / (projectName + ".stokpak"));
    if (!packed.ok) {
        return fail("cannot pack the game: " + packed.error);
    }
    result.files += 1;
    result.bytes += packed.bytes;

    std::ofstream launch(outDir / "stok_launch.txt", std::ios::binary);
    launch << "game\n";
    if (!launch) {
        return fail("cannot write stok_launch.txt");
    }
    if (makeZip) {
        const fs::path zip = fs::path(outDir.string() + ".zip");
        fs::remove(zip, ec);
        if (zipFolder(outDir, zip, result.warnings)) {
            result.zipFile = zip.string();
        }
    }
    result.ok = true;
    return result;
}

} // namespace stok
