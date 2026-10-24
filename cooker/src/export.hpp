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

// Task 9.11: copies a cooked project and the player next to it into `outDir` (decision 077):
//   <out>/stok_player.exe, *.dll, <module>.dll, engine_assets/, shaders/   (taken from `binDir`)
//   <out>/game/<name>.stokproj + data, ui, config, scenes, sounds, anim + .cache/cooked   (no source assets, no code)
//   <out>/stok_launch.txt  (one line, "game": the player reads it when started without --project)
// `outDir` must not exist or be empty.
ExportResult exportProject(const std::filesystem::path &projectRoot, const std::string &moduleName, const std::filesystem::path &binDir,
                           const std::filesystem::path &outDir);

} // namespace stok
