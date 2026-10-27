#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

namespace stok {

struct ExportResult {
    bool ok = false;
    std::string error;
    int files = 0;
    std::uintmax_t bytes = 0;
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

// Task 9.11: copies a cooked project and the player next to it into `outDir` (decision 077):
//   <out>/stok_player.exe, *.dll, <module>.dll, engine_assets/, shaders/   (taken from `binDir`)
//   <out>/game/<name>.stokproj + data, ui, config, scenes, sounds, anim + .cache/cooked   (no source assets, no code)
//   <out>/stok_launch.txt  (one line, "game": the player reads it when started without --project)
// `outDir` must not exist or be empty.
ExportResult exportProject(const std::filesystem::path &projectRoot, const std::string &moduleName, const std::filesystem::path &binDir,
                           const std::filesystem::path &outDir);

} // namespace stok
