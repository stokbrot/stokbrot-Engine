#pragma once

#include "stok/core/guid.hpp"
#include "stok/core/export.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace stok {

class Vfs;

// What a source file is, decided by its extension. A file with another extension is not an asset and is ignored.
//   Model    .gltf .glb
//   Texture  .png .jpg .jpeg .tga .hdr
//   Material .mat
enum class AssetType { Model, Texture, Material };

STOK_API const char *assetTypeName(AssetType type); // "model", "texture", "material"
STOK_API std::optional<AssetType> assetTypeFromPath(std::string_view path); // by extension, case-insensitive

// The sidecar next to every source asset: `crate.png` has `crate.png.meta`, a JSON file
//   { "metaVersion": 1, "guid": "<32 hex digits>", "importer": "texture", "settings": { ... } }
// The GUID is the asset's identity and survives renames and moves, as long as the .meta travels with its source.
// The settings object belongs to the importer (empty for now); changing it changes the asset's hash.
inline constexpr int META_VERSION = 1;

struct AssetRecord {
    Guid guid;
    std::string path;     // virtual path of the source, e.g. "project://assets/props/crate.png"
    AssetType type = AssetType::Texture;
    std::string importer; // from the .meta, e.g. "texture"
    std::string settings; // the .meta settings object as compact JSON with sorted keys
    uint64_t hash = 0;    // XXH3-64 over the source bytes and `settings`; changes when either changes
};

struct ScanIssue {
    std::string path;
    std::string message;
};

struct DuplicateGuid {
    Guid guid;
    std::vector<std::string> paths; // every source whose .meta carries this GUID
};

// The result of one scan. Lists are sorted by path so two scans of the same tree compare equal.
struct STOK_API ScanReport {
    std::string root;
    bool fix = false;
    std::vector<AssetRecord> assets;           // valid, unique GUIDs only
    std::vector<std::string> createdMetas;     // sources that got a new .meta (fix mode)
    std::vector<std::string> missingMetas;     // sources without a .meta (no-fix mode)
    std::vector<std::string> orphanMetas;      // .meta files whose source file is gone
    std::vector<DuplicateGuid> duplicates;     // a GUID used by several sources: never re-assigned, never in `assets`
    std::vector<ScanIssue> invalidMetas;       // unreadable, malformed or wrong-version .meta (never overwritten)
    std::vector<ScanIssue> ioErrors;           // a source that could not be read, a .meta that could not be written
    int64_t sourceFiles = 0;                   // files with an asset extension
    int64_t metaFiles = 0;
    int64_t bytesHashed = 0;
    double scanMs = 0.0;

    // Duplicate GUIDs, invalid .meta files and I/O errors are errors. Missing and orphan .meta files are
    // reported but do not fail a scan.
    bool ok() const { return duplicates.empty() && invalidMetas.empty() && ioErrors.empty(); }
    std::string toJson() const; // schemaVersion 1, printed by `stok_cooker scan`
};

// GUID <-> path map of the assets below one virtual folder. Not thread-safe; scan on one thread.
class STOK_API AssetDatabase {
  public:
    // Walks `root` (e.g. "project://assets") and reads every .meta. A missing root is an empty database.
    // With `fix`, a source without a .meta gets one with a new GUID (written through `vfs`, so the scheme needs a
    // writable mount). An existing .meta is never rewritten. Replaces the previous contents.
    const ScanReport &scan(Vfs &vfs, std::string_view root, bool fix);

    const ScanReport &report() const { return report_; }
    size_t size() const { return report_.assets.size(); }
    const AssetRecord *find(Guid guid) const;
    const AssetRecord *findByPath(std::string_view path) const;

    // True if the asset must be cooked (again): its cooked file cache://cooked/<guid>.stok is missing, unreadable or
    // invalid (any readCooked rejection, e.g. an old format or type version), belongs to another GUID or type, was
    // cooked by another importer version, or was cooked from different source bytes or settings (hash mismatch).
    // False means the cooked file is up to date, and also for a GUID that is not in the database (nothing to cook).
    // `reason` (optional) receives a short explanation either way.
    // A file cooked at fast quality (COOK_QUALITY_FAST, the editor's background cook) is up to date for `acceptFast` (default), and stale
    // for a full cook (`stok_cooker cook` without --fast, export): the full cook replaces it.
    bool needsCook(const Vfs &vfs, Guid guid, std::string *reason = nullptr, bool acceptFast = true) const;

    // How often needsCook said yes and no since the last scan() (the stats entry of this check).
    struct CookCheckStats {
        int64_t checked = 0;
        int64_t stale = 0;
        int64_t upToDate = 0;
    };
    CookCheckStats cookCheckStats() const { return cookChecks_; }

  private:
    mutable CookCheckStats cookChecks_;
    ScanReport report_;
    std::unordered_map<Guid, size_t> byGuid_;
    std::map<std::string, size_t, std::less<>> byPath_;
};

} // namespace stok
