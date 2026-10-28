#pragma once

#include "code_tools.hpp"
#include "player_process.hpp"

#include <chrono>
#include <filesystem>
#include <map>
#include <functional>
#include <string>
#include <vector>

namespace stok {
class FrameStats;
}

namespace stok::editor {

// U7: the Code menu: New Component..., Build Code (Ctrl+B), Open Code Folder, plus the New Component window. Build Code runs the generated
// build script as a child process (PlayerProcess); its output reaches the Console, where an error line opens at its file and line on a
// double click (openSource). The editor itself reloads the module after a good build (takeBuildSucceeded).
//
//   code.setProject(projectRoot, "mygame", editorDirectory);         // after a project opens; empty root = none
//   shell.setCodeMenu([&] { code.drawMenu(); });
//   shell.setOverlay([&] { code.drawWindows(); });
//   every frame: code.poll(); if (code.takeBuildSucceeded()) { reload the module }
class CodeMenu {
  public:
    CodeMenu() : build_("the code build", "editor.code_build") {}

    void setProject(const std::filesystem::path &root, const std::string &moduleName, const std::filesystem::path &editorDirectory);
    // A message for the status bar (text, isError): set by builds and by New Component.
    void setNotify(std::function<void(std::string, bool)> notify) { notify_ = std::move(notify); }

    void drawMenu();
    void drawWindows(); // the New Component window; call from the overlay every frame
    // Ctrl+B (when no text field has focus)
    void handleShortcuts();

    // Code on demand (decision 119): a project without code/ gets the scaffold the first time code is needed. The editor sets this; it copies
    // the scaffold, writes settings.gameModule and returns the module name.
    void setEnsureCode(std::function<bool(std::string *moduleName, std::string *error)> ensure) { ensureCode_ = std::move(ensure); }
    // True when code/CMakeLists.txt and a module name exist after the call (adds them if missing); false and `error` otherwise.
    bool ensureCode(std::string *error);

    bool startBuild(std::string *error);

    // G2 (decision 118): build on save. pollSources() watches code/src/ and code/CMakeLists.txt about every 0.5 s; 0.7 s after the last change
    // it starts a build (one queued rebuild if files change while a build runs). The editor passes the cvar editor.code.auto_build.
    using Clock = std::chrono::steady_clock;
    void setAutoBuild(bool enabled) { autoBuild_ = enabled; }
    void pollSources(Clock::time_point now);
    // A build the editor starts itself (a project opens without a built module): counted as an auto build.
    bool startAutoBuild(std::string *error);
    bool buildQueued() const { return sourcesDirty_; }
    bool building() { return build_.running(); }
    // Collects the build's output; at its end notifies and sets the flag takeBuildSucceeded() returns once.
    void poll();
    bool takeBuildSucceeded();

    // Opens a source file at a line in VS Code when `code` is on the PATH, else in the default program. Also used by the Console.
    static void openSource(const std::string &file, int line);
    // Off in headless runs (tests never open another program's window); openSource then only logs.
    static void setOpenSourceEnabled(bool enabled) { openSourceEnabled_ = enabled; }
    void openCodeFolder();
    // The Assets panel's Create > C++ Component...
    void openComponentWindow() {
        wantComponentWindow_ = true;
        componentError_.clear();
    }

    // editor.code.builds, .auto_builds, .build_failures, .components_created (+ editor.code_build.* of the process)
    void publishStats(FrameStats &stats) const;

    // Tests: what the window's Create button does, with these arguments.
    bool createComponent(const std::string &name, const std::vector<ComponentField> &fields, std::string *error);

  private:
    static inline bool openSourceEnabled_ = true;
    PlayerProcess build_;
    std::function<void(std::string, bool)> notify_;
    std::function<bool(std::string *, std::string *)> ensureCode_;
    std::filesystem::path projectRoot_;
    std::string moduleName_;
    std::filesystem::path editorDirectory_;
    bool buildWasRunning_ = false;
    bool buildSucceeded_ = false;
    bool wantComponentWindow_ = false;
    char componentName_[64] = "";
    struct FieldRow {
        char name[48] = "";
        int kind = 2; // float
    };
    std::vector<FieldRow> rows_;
    std::string componentError_;
    struct FileState {
        int64_t size = 0;
        std::filesystem::file_time_type time;
        bool operator==(const FileState &other) const { return size == other.size && time == other.time; }
    };
    using Snapshot = std::map<std::string, FileState>;
    Snapshot takeSnapshot() const;
    bool autoBuild_ = true;
    Snapshot sources_;
    Clock::time_point lastScan_{};
    Clock::time_point lastChange_{};
    bool sourcesDirty_ = false;
    int64_t autoBuilds_ = 0;
    int64_t builds_ = 0;
    int64_t buildFailures_ = 0;
    int64_t componentsCreated_ = 0;
};

} // namespace stok::editor
