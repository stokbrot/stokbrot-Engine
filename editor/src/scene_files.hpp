#pragma once

#include "stok/core/frame_stats.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace stok::editor {

// Task 13.2 and 13.3: which scene file is open, File > New Scene / Open Scene / Save As, and the
// "unsaved changes" question that comes before anything that would throw the open scene away (New,
// Open, Close Project, Exit, the window's close button).
//
//   files.setHooks(hooks);                 // what dirty means, how to save and what the confirmed
//   action does files.request(SceneFiles::Action::NewScene);   // asks first when the scene is
//   dirty, otherwise runs at once files.draw();                          // every frame, with the
//   ImGui context current: the three small windows
//
// Everything a person can click has a function here as well (answerUnsaved, saveAs, pick), which is
// what the headless tests call.
class SceneFiles {
public:
    enum class Action { None, NewScene, OpenScene, Quit, CloseProject };
    enum class Answer { Save, Discard, Cancel };

    struct Hooks {
        std::function<bool()> dirty;
        // Writes the open scene to the project-relative file; false and a message on failure.
        std::function<bool(const std::string &relative, std::string *error)> save;
        // Runs a confirmed action (the caller does the real work; for OpenScene `arg` is the
        // project-relative file).
        std::function<void(Action action, const std::string &arg)> perform;
        // The question was answered with Cancel (the window's close request must be taken back).
        std::function<void()> cancelled;
        std::function<void(const std::string &text, bool isError)> notify;
        std::function<std::filesystem::path()> projectRoot;
    };
    void setHooks(Hooks hooks) { hooks_ = std::move(hooks); }

    // The project-relative path of the open scene; empty = "Untitled" (never saved).
    const std::string &current() const { return current_; }
    void setCurrent(std::string relative) { current_ = std::move(relative); }

    // Runs `action` now, or after the unsaved-changes question when the scene is dirty.
    void request(Action action, std::string arg = {});
    // File > Save Scene and Ctrl+S: saves to the open file, or asks for a name when the scene is
    // untitled.
    void saveCurrentOrAsk();
    void openSaveAs();
    void openPicker();
    // The items of the File menu that belong here (New Scene, Open Scene..., Save As...).
    void drawMenuItems();
    void draw();

    // What the windows do on a click.
    void answerUnsaved(Answer answer);
    bool saveAs(std::string name, std::string *error);
    void pick(const std::string &relative);
    bool asking() const { return pending_.action != Action::None; }
    // "scenes/a b.scene" -> checked, normalised name ("" and an error for a name that is not
    // usable).
    std::string validateName(std::string name, std::string *error) const;
    static std::vector<std::string> listScenes(const std::filesystem::path &root);

    void publishStats(FrameStats &stats) const;

private:
    struct Pending {
        Action action = Action::None;
        std::string arg;
    };
    void finishPending();
    void cancelPending();

    Hooks hooks_;
    std::string current_;
    Pending pending_;
    bool wantUnsavedPopup_ = false;
    bool wantSaveAsPopup_ = false;
    bool wantPickerPopup_ = false;
    bool saveAsDone_ = false;
    bool saveAsForPending_ = false; // Save As was opened from the unsaved-changes window: after it
                                    // succeeds the pending action runs
    std::string nameText_;
    std::string nameError_;
    std::vector<std::string> scenes_;
    int64_t prompts_ = 0;
    int64_t saveAsCount_ = 0;
    int64_t discards_ = 0;
    int64_t cancels_ = 0;
};

} // namespace stok::editor
