#include "scene_files.hpp"

#include "file_ops.hpp"

#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"

#include <imgui.h>

#include <algorithm>
#include <cstdio>
#include <system_error>

STOK_DECLARE_LOG_CATEGORY(Editor)

namespace stok::editor {

namespace fs = std::filesystem;

std::vector<std::string> SceneFiles::listScenes(const fs::path &root) {
    std::vector<std::string> out;
    std::error_code ec;
    fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec);
    for (; !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (it->is_directory(ec)) {
            if (!name.empty() && (name[0] == '.' || name == "build")) {
                it.disable_recursion_pending();
            }
            continue;
        }
        if (it->path().extension() == ".scene") {
            out.push_back(fs::relative(it->path(), root, ec).generic_string());
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

std::string SceneFiles::validateName(std::string name, std::string *error) const {
    const auto fail = [&](const char *text) {
        if (error) {
            *error = text;
        }
        return std::string();
    };
    while (!name.empty() && name.front() == ' ') {
        name.erase(name.begin());
    }
    while (!name.empty() && name.back() == ' ') {
        name.pop_back();
    }
    std::replace(name.begin(), name.end(), '\\', '/');
    if (name.empty()) {
        return fail("Type a file name.");
    }
    if (name.size() < 6 || name.substr(name.size() - 6) != ".scene") {
        name += ".scene";
    }
    if (name.find(':') != std::string::npos || name.front() == '/' ||
        name.find("..") != std::string::npos) {
        return fail("The name must be a path inside the project (no drive letter, no ..).");
    }
    if (name.find("//") != std::string::npos || name.back() == '/' || name == ".scene") {
        return fail("That is not a file name.");
    }
    if (hooks_.projectRoot && name != current_) {
        std::error_code ec;
        if (fs::exists(hooks_.projectRoot() / name, ec)) {
            return fail("A file with that name exists already. Pick another name.");
        }
    }
    return name;
}

void SceneFiles::request(Action action, std::string arg) {
    STOK_PROFILE_ZONE("scene files request");
    pending_ = {action, std::move(arg)};
    if (!hooks_.dirty || !hooks_.dirty()) {
        finishPending();
        return;
    }
    ++prompts_;
    wantUnsavedPopup_ = true;
    STOK_LOG_INFO(Editor, "unsaved changes: asking before {}",
                  action == Action::NewScene       ? "New Scene"
                  : action == Action::OpenScene    ? "Open Scene"
                  : action == Action::CloseProject ? "Close Project"
                                                   : "closing");
}

void SceneFiles::finishPending() {
    const Pending done = std::move(pending_);
    pending_ = {};
    saveAsForPending_ = false;
    if (done.action != Action::None && hooks_.perform) {
        hooks_.perform(done.action, done.arg);
    }
}

void SceneFiles::cancelPending() {
    pending_ = {};
    saveAsForPending_ = false;
    ++cancels_;
    STOK_LOG_INFO(Editor, "unsaved changes: cancelled");
    if (hooks_.cancelled) {
        hooks_.cancelled();
    }
}

void SceneFiles::answerUnsaved(Answer answer) {
    if (!asking()) {
        return;
    }
    if (answer == Answer::Discard) {
        ++discards_;
        STOK_LOG_INFO(Editor, "unsaved changes: discarded");
        finishPending();
    } else if (answer == Answer::Cancel) {
        cancelPending();
    } else if (current_.empty()) {
        saveAsForPending_ = true; // the scene has no name yet: ask for one, then go on
        openSaveAs();
    } else {
        std::string error;
        if (hooks_.save && hooks_.save(current_, &error)) {
            if (hooks_.notify) {
                hooks_.notify("Saved " + current_, false);
            }
            finishPending();
        } else if (hooks_.notify) {
            hooks_.notify("Save failed: " + error,
                          true); // stays in the question: nothing was thrown away
        }
    }
}

void SceneFiles::saveCurrentOrAsk() {
    if (current_.empty()) {
        openSaveAs();
        return;
    }
    std::string error;
    const bool ok = hooks_.save && hooks_.save(current_, &error);
    if (hooks_.notify) {
        hooks_.notify(ok ? "Saved " + current_ : "Save failed: " + error, !ok);
    }
}

void SceneFiles::openSaveAs() {
    nameText_ = current_;
    if (current_
            .empty()) { // a name that is free: scenes/untitled.scene, scenes/untitled2.scene, ...
        nameText_ = "scenes/untitled.scene";
        std::error_code ec;
        for (int i = 2;
             hooks_.projectRoot && fs::exists(hooks_.projectRoot() / nameText_, ec) && i < 1000;
             ++i) {
            nameText_ = "scenes/untitled" + std::to_string(i) + ".scene";
        }
    }
    nameError_.clear();
    saveAsDone_ = false;
    wantSaveAsPopup_ = true;
}

void SceneFiles::openPicker() {
    STOK_PROFILE_ZONE("scene files list");
    scenes_ = hooks_.projectRoot ? listScenes(hooks_.projectRoot()) : std::vector<std::string>();
    wantPickerPopup_ = true;
}

bool SceneFiles::saveAs(std::string name, std::string *error) {
    STOK_PROFILE_ZONE("scene files save as");
    const std::string checked = validateName(std::move(name), error);
    if (checked.empty()) {
        return false;
    }
    if (!hooks_.save || !hooks_.save(checked, error)) {
        return false;
    }
    current_ = checked;
    saveAsDone_ = true;
    ++saveAsCount_;
    STOK_LOG_INFO(Editor, "scene saved as {}", checked);
    if (hooks_.notify) {
        hooks_.notify("Saved " + checked, false);
    }
    if (saveAsForPending_) {
        finishPending();
    }
    return true;
}

void SceneFiles::pick(const std::string &relative) {
    request(Action::OpenScene, relative);
}

void SceneFiles::drawMenuItems() {
    if (ImGui::MenuItem("New Scene")) {
        request(Action::NewScene);
    }
    if (ImGui::MenuItem("Open Scene...")) {
        openPicker();
    }
    if (ImGui::MenuItem("Save Scene As...")) {
        openSaveAs();
    }
    if (ImGui::MenuItem("Rename Scene...", nullptr, false, !current_.empty())) {
        openRename({});
    }
    if (ImGui::MenuItem("Delete Scene...", nullptr, false, !current_.empty())) {
        openDelete({});
    }
}

void SceneFiles::openDelete(const std::string &relative) {
    target_ = relative.empty() ? current_ : relative;
    targetError_.clear();
    wantDeletePopup_ = !target_.empty();
}

void SceneFiles::openRename(const std::string &relative) {
    target_ = relative.empty() ? current_ : relative;
    renameText_ = target_;
    targetError_.clear();
    wantRenamePopup_ = !target_.empty();
}

bool SceneFiles::deleteScene(const std::string &relative, std::string *error) {
    STOK_PROFILE_ZONE("scene delete");
    const auto fail = [&](std::string text) {
        if (error) {
            *error = std::move(text);
        }
        return false;
    };
    if (!hooks_.projectRoot) {
        return fail("No project is open.");
    }
    const std::string start = hooks_.startScene ? hooks_.startScene() : std::string();
    if (relative == start) {
        return fail("This is the start scene of the project. Pick another start scene in Project Settings first.");
    }
    const fs::path file = hooks_.projectRoot() / relative;
    std::error_code ec;
    if (relative.empty() || !fs::is_regular_file(file, ec)) {
        return fail("The scene file does not exist.");
    }
    std::string trashError;
    const bool moved = hooks_.trash ? hooks_.trash(file, &trashError) : moveToRecycleBin(file, &trashError);
    if (!moved) {
        return fail(trashError);
    }
    ++deleted_;
    STOK_LOG_INFO(Editor, "deleted scene {}", relative);
    if (relative == current_) {
        // the open scene is gone: continue in the start scene (no question, the file is deleted already)
        current_.clear();
        if (hooks_.perform && !start.empty()) {
            hooks_.perform(Action::OpenScene, start);
        }
    }
    if (hooks_.notify) {
        hooks_.notify("Deleted " + relative + " (Recycle Bin)", false);
    }
    return true;
}

bool SceneFiles::renameScene(const std::string &relative, std::string newName, std::string *error) {
    STOK_PROFILE_ZONE("scene rename");
    if (!hooks_.projectRoot) {
        if (error) {
            *error = "No project is open.";
        }
        return false;
    }
    const std::string name = validateName(std::move(newName), error);
    if (name.empty()) {
        return false;
    }
    if (name == relative) {
        if (error) {
            *error = "That is the current name.";
        }
        return false;
    }
    const fs::path from = hooks_.projectRoot() / relative;
    const fs::path to = hooks_.projectRoot() / name;
    std::error_code ec;
    if (!fs::is_regular_file(from, ec)) {
        if (error) {
            *error = "The scene file does not exist.";
        }
        return false;
    }
    fs::create_directories(to.parent_path(), ec);
    fs::rename(from, to, ec);
    if (ec) {
        if (error) {
            *error = "Cannot rename: " + ec.message();
        }
        return false;
    }
    if (hooks_.startScene && hooks_.setStartScene && hooks_.startScene() == relative) {
        std::string startError;
        if (!hooks_.setStartScene(name, &startError)) {
            STOK_LOG_WARN(Editor, "start scene not updated: {}", startError);
        }
    }
    if (relative == current_) {
        current_ = name;
    }
    ++renamed_;
    STOK_LOG_INFO(Editor, "renamed scene {} to {}", relative, name);
    if (hooks_.notify) {
        hooks_.notify("Renamed to " + name, false);
    }
    return true;
}

void SceneFiles::draw() {
    if (wantUnsavedPopup_) {
        ImGui::OpenPopup("Unsaved changes");
        wantUnsavedPopup_ = false;
    }
    if (wantSaveAsPopup_) {
        ImGui::OpenPopup("Save Scene As");
        wantSaveAsPopup_ = false;
    }
    if (wantPickerPopup_) {
        ImGui::OpenPopup("Open Scene");
        wantPickerPopup_ = false;
    }
    if (wantDeletePopup_) {
        ImGui::OpenPopup("Delete Scene");
        wantDeletePopup_ = false;
    }
    if (wantRenamePopup_) {
        ImGui::OpenPopup("Rename Scene");
        wantRenamePopup_ = false;
    }
    const ImVec2 center = ImGui::GetMainViewport()->GetCenter();

    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("Delete Scene", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Delete the scene \"%s\"?", target_.c_str());
        ImGui::TextDisabled("The file goes to the Recycle Bin.");
        if (target_ == current_) {
            ImGui::TextDisabled("It is open: the start scene opens instead (unsaved changes are lost).");
        }
        ImGui::Spacing();
        if (ImGui::Button("Delete", ImVec2(100, 0))) {
            if (deleteScene(target_, &targetError_)) {
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(100, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            ImGui::CloseCurrentPopup();
        }
        if (!targetError_.empty()) {
            ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f), "%s", targetError_.c_str());
        }
        ImGui::EndPopup();
    }

    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("Rename Scene", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("New name for \"%s\":", target_.c_str());
        ImGui::SetNextItemWidth(360.0f);
        if (ImGui::IsWindowAppearing()) {
            ImGui::SetKeyboardFocusHere();
        }
        char buffer[256];
        std::snprintf(buffer, sizeof(buffer), "%s", renameText_.c_str());
        const bool entered = ImGui::InputText("##rename", buffer, sizeof(buffer),
                                              ImGuiInputTextFlags_EnterReturnsTrue);
        renameText_ = buffer;
        ImGui::Spacing();
        const bool rename = ImGui::Button("Rename", ImVec2(100, 0)) || entered;
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(100, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            ImGui::CloseCurrentPopup();
        } else if (rename) {
            if (renameScene(target_, renameText_, &targetError_)) {
                ImGui::CloseCurrentPopup();
            }
        }
        if (!targetError_.empty()) {
            ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f), "%s", targetError_.c_str());
        }
        ImGui::EndPopup();
    }

    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("Unsaved changes", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        if (!asking()) {
            ImGui::CloseCurrentPopup(); // answered through a function (a test) while the window was
                                        // up
        } else {
            ImGui::Text("The scene \"%s\" has changes that are not saved.",
                        current_.empty() ? "Untitled" : current_.c_str());
            ImGui::Spacing();
            if (ImGui::Button("Save", ImVec2(100, 0))) {
                answerUnsaved(Answer::Save);
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Discard", ImVec2(100, 0))) {
                answerUnsaved(Answer::Discard);
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel", ImVec2(100, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
                answerUnsaved(Answer::Cancel);
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::EndPopup();
    }

    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("Save Scene As", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        if (saveAsDone_) { // saved through saveAs() (a test) while the window was up
            saveAsDone_ = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::TextUnformatted("File name, inside the project folder:");
        ImGui::SetNextItemWidth(360.0f);
        if (ImGui::IsWindowAppearing()) {
            ImGui::SetKeyboardFocusHere();
        }
        char buffer[256];
        std::snprintf(buffer, sizeof(buffer), "%s", nameText_.c_str());
        if (ImGui::InputText("##name", buffer, sizeof(buffer))) {
            nameText_ = buffer;
        }
        ImGui::Spacing();
        bool save = ImGui::Button("Save", ImVec2(100, 0));
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(100, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            if (saveAsForPending_) {
                cancelPending();
            }
            ImGui::CloseCurrentPopup();
        } else if (save) {
            std::string error;
            if (saveAs(nameText_, &error)) {
                saveAsDone_ = false;
                ImGui::CloseCurrentPopup();
            } else {
                nameError_ = error;
            }
        }
        if (!nameError_.empty()) {
            ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f), "%s", nameError_.c_str());
        }
        ImGui::EndPopup();
    }

    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("Open Scene", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        if (scenes_.empty()) {
            ImGui::TextDisabled("This project has no .scene files yet.");
        }
        std::string chosen;
        if (!scenes_.empty() &&
            ImGui::BeginChild("##scenes", ImVec2(420, 220), ImGuiChildFlags_Borders)) {
            for (const std::string &scene : scenes_) {
                if (ImGui::Selectable(scene.c_str(), scene == current_,
                                      ImGuiSelectableFlags_AllowDoubleClick) &&
                    ImGui::IsMouseDoubleClicked(0)) {
                    chosen = scene;
                }
            }
        }
        if (!scenes_.empty()) {
            ImGui::EndChild();
            ImGui::TextDisabled("Double click a scene to open it.");
        }
        if (ImGui::Button("Cancel", ImVec2(100, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            ImGui::CloseCurrentPopup();
        }
        if (!chosen.empty()) {
            ImGui::CloseCurrentPopup();
            pick(chosen);
        }
        ImGui::EndPopup();
    }
}

void SceneFiles::publishStats(FrameStats &stats) const {
    stats.setCounter("editor.files.prompts", prompts_);
    stats.setCounter("editor.files.discards", discards_);
    stats.setCounter("editor.files.cancels", cancels_);
    stats.setCounter("editor.files.save_as", saveAsCount_);
    stats.setCounter("editor.files.deleted", deleted_);
    stats.setCounter("editor.files.renamed", renamed_);
}

} // namespace stok::editor
