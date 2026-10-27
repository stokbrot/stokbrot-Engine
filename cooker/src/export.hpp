#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace stok {

struct ExportResult {
    bool ok = false;
    std::string error;
    int files = 0;
    std::uintmax_t bytes = 0;
    std::string zipFile;               // set when a .zip was requested and written
    std::vector<std::string> warnings; // not fatal: no zip tool, no MSVC runtime DLLs found
};

struct PackResult {
    bool ok = false;
    std::string error;
    int files = 0;
    std::uintmax_t bytes = 0; // size of the archive
};

// Task 12.1a: packs everything a running game reads into one .stokpak (decision 112): the project's runtime folders
// (project://data, ui, config, scenes, sounds, anim, particles), the cooked assets (.cache/cooked -> cache://cooked) and,
// if `engineAssets` is not empty, that folder as engine://. Source assets (assets/) and code/ stay out.
PackResult packProject(const std::filesystem::path &projectRoot, const std::filesystem::path &engineAssets, const std::filesystem::path &outPak);

// Task 9.11, reworked in 12.2 (decisions 077, 110, 113): copies a cooked project and the player next to it into `outDir`:
//   <out>/stok_player.exe, *.dll, <module>.dll, the MSVC runtime DLLs (app-local)   (taken from `binDir`)
//   <out>/game/<name>.stokproj + <name>.stokpak   (the pak holds engine_assets, the runtime folders and the cooked assets: nothing loose)
//   <out>/stok_launch.txt  (one line, "game": the player reads it when started without --project)
// With `makeZip` also `<out>.zip` (tar.exe of Windows). `outDir` must not exist or be empty.
ExportResult exportProject(const std::filesystem::path &projectRoot, const std::string &moduleName, const std::filesystem::path &binDir,
                           const std::filesystem::path &outDir, bool makeZip = false);

} // namespace stok
