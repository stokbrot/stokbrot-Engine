#pragma once

#include "stok/core/export.hpp"
#include "stok/core/vfs.hpp"
#include "stok/scene/reflection.hpp"
#include "stok/scene/world.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>

// Save games (Task 9.7, decision 073): `user://saves/<slot>.save`, a JSON file written through the reflection registry.
//
//   { "format": "stok.save", "version": 1, "slot": "checkpoint", "time": 1761300000, "level": "level",
//     "progress": { "checkpoints": "1" },
//     "scene": { "format": "stok.scene", "version": 1, "entities": [ ... ] } }
//
// `scene` holds the entities that carry the `Saved` tag (and, as in every scene file, only those whose parent is saved too) with all their
// reflected components; `progress` is the game's own key/value store (the façade's setProgress). Loading destroys the entities that carry
// `Saved` now and creates the saved ones with their old GUIDs, so references between them hold; entities without the tag are not touched.
// Loading is all or nothing: a file that is not JSON, has another format, a version this build does not know (newer) or a scene the registry
// cannot read is refused with a message naming the file, and the world keeps the entities it had.
// `version` is SAVE_VERSION. An older file goes through migrateSaveText() (one step per version) before it is read; version 0 had no
// header fields, its entities at the top level and its progress under "state".
namespace stok {

class FrameStats;

inline constexpr const char *SAVE_FORMAT = "stok.save";
inline constexpr int SAVE_VERSION = 1;

struct SaveData {
    std::string level;                           // what the game was playing (the scene name)
    std::map<std::string, std::string> progress; // the game's own state
};

struct SaveHeader {
    std::string slot;
    int version = 0; // as found in the file, before migration
    int64_t unixTime = 0;
    std::string level;
};

struct SaveGameStats {
    int64_t saves = 0, loads = 0, refused = 0, migrations = 0;
    int64_t entitiesSaved = 0, entitiesLoaded = 0;
};

// A slot name is 1 to 32 characters of a-z, A-Z, 0-9, '_' and '-'.
STOK_API bool validSaveSlot(std::string_view slot);

// Brings a save file of any older version up to SAVE_VERSION: returns the new text, `fromVersion` is the file's version. Nothing to do for a
// current file (the text comes back unchanged). Not JSON, not a save file, or a newer version: empty optional and a message naming `source`.
STOK_API std::optional<std::string> migrateSaveText(std::string_view text, std::string_view source, int *fromVersion, std::string *error);

class STOK_API SaveGame {
  public:
    // `world`, `registry` and `vfs` must outlive the object. `vfs` needs a writable "user" mount.
    SaveGame(World &world, const TypeRegistry &registry, Vfs &vfs);

    bool exists(std::string_view slot) const;
    // The header of a slot without reading the entities; empty (and a message) for a missing or unreadable file.
    std::optional<SaveHeader> header(std::string_view slot, std::string *error) const;

    bool save(std::string_view slot, const SaveData &data, std::string *error);
    // `data` is filled only on success. On failure the world is as it was.
    bool load(std::string_view slot, SaveData *data, std::string *error);

    SaveGameStats stats() const { return stats_; }
    // save.saves, save.loads, save.refused, save.migrations, save.entities_saved, save.entities_loaded
    void publishStats(FrameStats &out) const;

  private:
    World &world_;
    const TypeRegistry &registry_;
    Vfs &vfs_;
    SaveGameStats stats_;
};

} // namespace stok
