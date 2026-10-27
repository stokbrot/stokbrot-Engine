#pragma once

#include "stok/core/guid.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace stok {
class FrameStats;
}

namespace stok::editor {

// Editor round 1 (decision 099): cooks the open project's assets in the background so the editor never shows fallback cubes for a model nobody cooked.
// A thread runs `stok_cooker scan --fix` (new sources get a .meta) and `stok_cooker cook` (only stale assets are cooked) as hidden subprocesses:
// once when it starts and again whenever the files below <project>/assets change (polled by path, size and modification time). The importer
// libraries stay out of the editor (decision 023). The main thread calls poll() once per frame; it never blocks.
//
//   AutoCooker cooker({.cookerExe = ..., .projectFolder = ...});
//   each frame:  for (Guid g : cooker.poll()) assets.reload(g);   // the real model replaces the fallback cube
//   status bar:  cooker.status().text
class AutoCooker {
  public:
    struct Config {
        std::filesystem::path cookerExe;     // stok_cooker.exe (next to the editor)
        std::filesystem::path projectFolder; // passed as --project
        int64_t intervalMs = 500;            // how often the assets folder is looked at
        bool fast = true;                    // stok_cooker cook --fast: editor quality (textures at most 512 px), a normal cook replaces it later
        uint32_t testDelayMs = 0;            // tests: the cooker waits this long after every texture (a slow cook of a small project)
    };

    struct Status {
        bool running = false;     // a cooker process is running or a run is queued
        int64_t cooked = 0;       // assets cooked since the cooker was made
        int64_t failed = 0;       // assets that did not cook (the last message names the file)
        int64_t runs = 0;         // scan + cook rounds finished
        std::string text;         // one line for the status bar: "Cooked crate.gltf", "Cook failed: ...", "" = nothing to say
        std::string progress;     // while running and the cooker reports it: "Cooking ABeautifulGame 12/43 textures (asset 1/3)"
        double fraction = -1.0;   // 0..1 of the textures of the current asset, -1 = not known
        bool cancelled = false;   // the last round was cancelled (the text says so); nothing runs until the next change or requestCook()
        bool error = false;       // the text is an error
        std::vector<std::string> failures; // "path: message" of the assets that failed in the last run
    };

    explicit AutoCooker(Config config);
    ~AutoCooker(); // cancels a cooker process in progress (it is terminated), joins the thread: returns in well under a second
    AutoCooker(const AutoCooker &) = delete;
    AutoCooker &operator=(const AutoCooker &) = delete;

    // Main thread: the GUIDs cooked since the last call (the caller asks the asset manager to reload them). Never blocks.
    std::vector<Guid> poll();
    // Asks for a round now (the Refresh button), even if no file changed.
    void requestCook();
    // Terminates the cooker process of the running round (the Cancel button). Files it already wrote stay; a half-written one is invalid and cooked again.
    void cancel();
    Status status() const;

    // editor.cook.runs, .cooked, .failed, .running, .scans, .last_run_ms
    void publishStats(FrameStats &stats) const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace stok::editor
