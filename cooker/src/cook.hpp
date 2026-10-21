#pragma once

#include "importers/model_importer.hpp"
#include "importers/texture_importer.hpp"
#include "stok/asset/asset_database.hpp"
#include "stok/core/guid.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace stok {

class Vfs;

enum class CookStatus { Cooked, UpToDate, Skipped, Failed };
const char *cookStatusName(CookStatus status); // "cooked", "upToDate", "skipped", "failed"

struct CookEntry {
    Guid guid;
    std::string path;
    AssetType type = AssetType::Model;
    CookStatus status = CookStatus::Skipped;
    std::string message;     // why: the stale reason, the skip reason or the error
    uint64_t cookedBytes = 0; // size of the written .stok file
    double ms = 0.0;
    std::optional<ModelImportStats> model;
    std::optional<TextureImportStats> texture;
    int64_t subMaterials = 0; // a model also cooks its glTF materials and the images they use (Task 3.5)
    int64_t subTextures = 0;
};

struct CookReport {
    std::vector<CookEntry> entries; // in asset path order
    int64_t cooked = 0, upToDate = 0, skipped = 0, failed = 0;
    double totalMs = 0.0;

    bool ok() const { return failed == 0; }
    std::string toJson() const; // schemaVersion 1, printed by `stok_cooker cook`
};

// Cooks every asset of `database` whose cooked file is missing or stale (`force`: all of them), or just `only`.
// Models and textures are imported; the other asset types have no importer yet and are reported as skipped. Cooked files are
// written through `vfs` to cache://cooked/<guid>.stok, which needs a writable "cache" mount. Importing is
// deterministic, so cooking the same source twice writes identical files.
CookReport cookAssets(Vfs &vfs, const AssetDatabase &database, std::optional<Guid> only, bool force);

} // namespace stok
