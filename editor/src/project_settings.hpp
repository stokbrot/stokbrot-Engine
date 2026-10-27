#pragma once

#include "input_config.hpp"
#include "stok/core/project.hpp"

#include <cstdint>
#include <map>
#include <string>

namespace stok {
class FrameStats;
}

namespace stok::editor {

// The Project Settings window (Task 6.8, File > Project Settings...): the start scene and the project's `settings` table of the open .stokproj.
// Edits are made on a copy; Save writes the file (every other field of it stays as it was), Revert drops the edits. The name and engine version
// are shown but not edited. A setting is a bool, integer, number or string; `fixedTickRate` is the one the player reads.
//
//   settings.open();                       // File > Project Settings...
//   settings.draw(project);                // every frame, outside the panels; draws nothing while closed
class ProjectSettings {
  public:
    void open() { open_ = true; reload_ = true; }
    void close() { open_ = false; }
    bool isOpen() const { return open_; }
    // `project` is the open project (edited in place when Save is pressed); a closed window or a null project draws nothing.
    void draw(Project *project);

    // editor.settings.saves, editor.settings.save_failures
    void publishStats(FrameStats &stats) const;

  private:
    void drawInput(Project *project);
    void loadInput(Project *project);
    bool open_ = false;
    bool reload_ = true; // take the project's values into the edit copy at the next draw
    std::string startScene_;
    std::map<std::string, Project::SettingValue, std::less<>> settings_;
    char newKey_[48] = "";
    int newType_ = 0;
    std::string message_;
    bool messageIsError_ = false;
    int64_t saves_ = 0;
    int64_t saveFailures_ = 0;
    // Input tab (U6): the working copy of config/input.json
    InputJson input_;
    bool inputLoaded_ = false;
    bool inputExists_ = false;
    bool inputDirty_ = false;
    std::string inputMessage_;
    bool inputMessageIsError_ = false;
    char newAction_[48] = "";
    int newActionType_ = 0;
    int captureContext_ = -1; // the action waiting for a key press
    int captureAction_ = -1;
    int64_t inputSaves_ = 0;
};

} // namespace stok::editor
