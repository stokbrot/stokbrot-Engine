#pragma once

#include "stok/core/cvar.hpp"
#include "stok/core/export.hpp"
#include "stok/core/vfs.hpp"
#include "stok/scene/data_reflection.hpp"
#include "stok/scene/world.hpp"

#include <entt/core/type_info.hpp>

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// Data-driven content (Task 8.5, decision 064): every `*.json` file in `project://data/` is a data object of a struct registered with
// registerStruct (Task 8.4). A file names its struct in a top-level "$type" key and is named after its file name without extension:
//
//   project://data/tuning.json           { "$type": "fps_game.Tuning", "playerSpeed": 6.5, "maxHealth": 120 }
//
//   const fps_game::Tuning *tuning = stok::dataStore(world)->get<fps_game::Tuning>("tuning");
//   if (tuning) { speed = tuning->playerSpeed; }
//
// The store watches the files (one stat per file per poll interval) and reloads a changed one: the object is read completely into a fresh
// copy and only a file that passed every check replaces the running data (fields the file leaves out have the struct's defaults). A broken
// file keeps the last good data and is reported once (log category `data`, errors()) with the file and the path of the field; it is not read
// again until it changes. New files in the folder are picked up too. None of this depends on the game module's hot reload (Task 8.3): the two
// only meet in suspend() / resume(), which the program calls around a module reload because data objects of module structs must not outlive
// the module's code. get() returns a pointer that stays valid until the next poll() or suspend(): do not keep it across frames.
//
// Main thread only. A program that never calls poll() still has the data loaded once by the first scan().

namespace stok {

class STOK_API DataStore {
  public:
    // `directory` is a virtual path such as "project://data". The registry and the file system must outlive the store.
    DataStore(const TypeRegistry &types, Vfs &vfs, std::string directory = "project://data");
    ~DataStore();
    DataStore(const DataStore &) = delete;
    DataStore &operator=(const DataStore &) = delete;

    // How often poll() looks at the disk (default 250 ms; 0 = every call).
    void setPollInterval(int64_t milliseconds) { pollMilliseconds_ = milliseconds; }

    // Looks at the folder and at every known file now and loads what is new or changed. Returns the number of files whose data changed.
    size_t scan();
    // scan(), but only once per poll interval.
    size_t poll();

    // The data of file `name` (no extension) if it is loaded and its struct is T; nullptr otherwise.
    template <class T>
    const T *get(std::string_view name) const {
        return static_cast<const T *>(find(name, entt::type_hash<T>::value()));
    }

    // A file that failed to load: its name and message ("project://data/tuning.json: waves[2].count: reason"). Empty when all files are fine.
    // A file that failed after an earlier good read is still listed here while the old data keeps running.
    std::vector<std::pair<std::string, std::string>> errors() const;

    // Module hot reload: destroys every data object (structs of the module are about to go away) / loads every file again from disk.
    void suspend();
    void resume();

    // The names (file names without extension) of the files that are loaded, in alphabetical order.
    std::vector<std::string> names() const;
    size_t fileCount() const { return entries_.size(); }
    int64_t reloadAttempts() const { return reloads_ + failures_; } // changed files read since the start, good or bad (plus first reads that failed)
    size_t loadedCount() const;
    void publishStats(FrameStats &out) const; // data.files, .loaded, .reloads, .reload_failures, .errors

  private:
    struct Entry {
        std::string path;     // virtual path of the file
        std::string typeName; // from "$type" of the last read that got that far
        size_t typeHash = 0;
        void *object = nullptr; // owned; created and destroyed by the struct's own functions
        bool seen = false;
        uint64_t size = 0;
        int64_t time = 0;
        std::string error; // of the last failed read of the current version of the file
    };

    const void *find(std::string_view name, size_t typeHash) const;
    bool load(const std::string &name, Entry &entry);
    void destroyObject(Entry &entry);

    const TypeRegistry &types_;
    Vfs &vfs_;
    std::string directory_;
    std::map<std::string, Entry> entries_; // by file name without extension
    int64_t pollMilliseconds_ = 250;
    int64_t nextPollNanoseconds_ = 0;
    int64_t reloads_ = 0;
    int64_t failures_ = 0;
};

// Lets systems of a game module find the store (the player attaches it to the world; the façade of Task 8.6 wraps this). Null if none.
STOK_API void attachDataStore(World &world, DataStore *store);
STOK_API DataStore *dataStore(World &world);

// data.hot_reload (watch the data files, default true), data.poll_ms and the test aid data.exit_after_reloads.
STOK_API void registerDataCVars(CVarRegistry &registry);

} // namespace stok
