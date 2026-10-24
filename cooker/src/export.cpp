#include "export.hpp"

#include "stok/core/profile.hpp"

#include <array>
#include <fstream>
#include <string_view>

namespace stok {

namespace fs = std::filesystem;

namespace {

// Folders of a project that a running game reads; assets/ (sources) and code/ stay behind, the cooked result is in .cache/cooked
constexpr std::array<std::string_view, 6> PROJECT_FOLDERS = {"data", "ui", "config", "scenes", "sounds", "anim"};

// Test modules and other game modules sit in the same bin folder as the engine DLLs
bool skipLibrary(const std::string &stem, const std::string &moduleName) {
    if (stem == moduleName) {
        return false;
    }
    return stem.starts_with("stok_probe") || stem.starts_with("stok_reload") || stem.starts_with("fps_game") || stem.starts_with("stok_test");
}

} // namespace

ExportResult exportProject(const fs::path &projectRoot, const std::string &moduleName, const fs::path &binDir, const fs::path &outDir) {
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
    for (const char *folder : {"engine_assets", "shaders"}) {
        if (fs::is_directory(binDir / folder) && !copyTree(binDir / folder, outDir / folder)) {
            return fail(std::string("cannot copy ") + folder + ": " + ec.message());
        }
    }

    const fs::path game = outDir / "game";
    for (const fs::directory_entry &entry : fs::directory_iterator(projectRoot, ec)) {
        if (entry.is_regular_file() && entry.path().extension() == ".stokproj" && !copyFile(entry.path(), game / entry.path().filename())) {
            return fail("cannot copy the project file: " + ec.message());
        }
    }
    for (const std::string_view folder : PROJECT_FOLDERS) {
        const fs::path from = projectRoot / folder;
        if (fs::is_directory(from) && !copyTree(from, game / folder)) {
            return fail("cannot copy project folder " + std::string(folder) + ": " + ec.message());
        }
    }
    if (!fs::is_directory(projectRoot / ".cache" / "cooked")) {
        return fail("the project has no cooked assets (.cache/cooked)");
    }
    if (!copyTree(projectRoot / ".cache" / "cooked", game / ".cache" / "cooked")) {
        return fail("cannot copy the cooked assets: " + ec.message());
    }

    std::ofstream launch(outDir / "stok_launch.txt", std::ios::binary);
    launch << "game\n";
    if (!launch) {
        return fail("cannot write stok_launch.txt");
    }
    result.ok = true;
    return result;
}

} // namespace stok
