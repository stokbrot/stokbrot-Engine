#pragma once

#include "importers/model_importer.hpp"
#include "importers/texture_importer.hpp"
#include "stok/asset/asset_database.hpp"
#include "stok/core/guid.hpp"

#include <cstdint>
#include <functional>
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

// What the cook tells while it works (stok_cooker cook --progress-file writes these as JSON lines).
//   Begin:   `total` assets are stale and will be cooked
//   Asset:   asset number `index` of `total` starts (`path`); it has `textures` sub-textures
//   Texture: `done` of `textures` sub-textures of the current asset are finished
struct CookProgress {
    enum class Event { Begin, Asset, Texture } event = Event::Begin;
    int64_t index = 0, total = 0;
    int64_t done = 0, textures = 0;
    std::string path;
};

struct CookOptions {
    std::optional<Guid> only;
    bool force = false;
    // Fast quality (the editor's background cook): textures are cooked no larger than FAST_TEXTURE_MAX_SIZE pixels per side. The cooked
    // file records it in its header (COOK_QUALITY_FAST); a normal cook treats such a file as stale and replaces it.
    bool fast = false;
    uint32_t workers = 0; // textures of a model compressed at once (0 = cores - 1, at least 1)
    std::function<void(const CookProgress &)> progress; // called from several threads, but never at the same time
    uint32_t testDelayMs = 0; // tests: wait this long after every texture (a slow cook of a small project)
};
inline constexpr uint32_t FAST_TEXTURE_MAX_SIZE = 512;

CookReport cookAssets(Vfs &vfs, const AssetDatabase &database, const CookOptions &options);

// Cooks every asset of `database` whose cooked file is missing or stale (`force`: all of them), or just `only`.
// Models and textures are imported; the other asset types have no importer yet and are reported as skipped. Cooked files are
// written through `vfs` to cache://cooked/<guid>.stok, which needs a writable "cache" mount. Importing is
// deterministic, so cooking the same source twice writes identical files.
CookReport cookAssets(Vfs &vfs, const AssetDatabase &database, std::optional<Guid> only, bool force);

} // namespace stok
