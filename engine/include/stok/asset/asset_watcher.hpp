#pragma once

#include "stok/core/export.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

// Hot reload (Task 3.7, dev builds): a thread that polls the source assets of a project, cooks the ones that changed with
// `stok_cooker cook --only <guid>` (a subprocess, so the importer libraries stay out of the player), and tells the asset manager to reload
// them. The frame loop only calls poll().
//
//   AssetWatcher watcher(vfs, {.cookerExe = ..., .projectFolder = ..., .intervalMs = 500});   // logs "hot reload watching ..."
//   each frame:  watcher.poll(assets);
//
// What it sees: files below `assetsRoot` (sources and their .meta files) by modification time and size every `intervalMs`; only when
// something changed it scans the folder (hashing the sources) and cooks the assets whose hash changed since the last scan. A source that
// does not cook (a broken PNG) is reported once with the cooker's message and left alone until its content changes again; the old cooked
// file, and so the old asset in the game, stays. A new source file without a .meta is not an asset yet (run `stok_cooker scan --fix`).
// Known limit: an external file a model refers to (.bin, image next to a .gltf) is not an asset and does not make the model stale.

namespace stok {

class AssetManager;
class FrameStats;
class Vfs;

struct AssetWatcherConfig {
    std::filesystem::path cookerExe;     // stok_cooker
    std::filesystem::path projectFolder; // passed to the cooker as --project
    std::string assetsRoot = "project://assets";
    int64_t intervalMs = 500;
};

struct AssetWatcherStats {
    int64_t polls = 0;            // directory snapshots taken
    int64_t changesSeen = 0;      // snapshots that differed from the one before
    int64_t cooks = 0;            // cooker subprocesses started
    int64_t cookFailures = 0;     // ... that ended with an error
    int64_t reloadsRequested = 0; // AssetManager::reload calls made by poll()
};

class STOK_API AssetWatcher {
  public:
    // `vfs` must outlive the watcher. Takes the first snapshot before it returns, so a change made after the constructor is seen.
    AssetWatcher(Vfs &vfs, const AssetWatcherConfig &config);
    ~AssetWatcher(); // stops and joins the thread (a cook in progress is waited for)
    AssetWatcher(const AssetWatcher &) = delete;
    AssetWatcher &operator=(const AssetWatcher &) = delete;

    // Main thread, once per frame: asks `assets` to reload what was cooked since the last call. Never blocks.
    void poll(AssetManager &assets);

    AssetWatcherStats stats() const;
    // asset.watcher.polls / changes / cooks / cook_failures / reloads_requested
    void publishStats(FrameStats &out) const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace stok
