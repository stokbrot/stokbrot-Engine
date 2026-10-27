#include "project_settings.hpp"

#include "scene_files.hpp"
#include "stok/core/frame_stats.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"

#include <imgui.h>

STOK_DECLARE_LOG_CATEGORY(Editor)

namespace stok::editor {

void ProjectSettings::draw(Project *project) {
    if (!open_ || !project) {
        return;
    }
    STOK_PROFILE_ZONE("project settings");
    if (reload_) {
        startScene_ = project->startScene();
        settings_ = project->settings();
        message_.clear();
        inputLoaded_ = false;
        reload_ = false;
    }
    ImGuiViewport *viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(560.0f, 480.0f), ImGuiCond_Appearing);
    if (ImGui::Begin("Project Settings", &open_, ImGuiWindowFlags_NoDocking)) {
        ImGui::Text("Project: %s", project->name().c_str());
        ImGui::TextDisabled("engine %s   %s", project->engineVersion().c_str(),
                            project->projectFile().string().c_str());
        ImGui::Separator();
        if (ImGui::BeginTabBar("##settingstabs")) {
        if (ImGui::BeginTabItem("General")) {

        // Task 13.2: a list of the project's .scene files, not a text field
        ImGui::SetNextItemWidth(-120.0f);
        if (ImGui::BeginCombo("Start scene", startScene_.c_str())) {
            for (const std::string &file : SceneFiles::listScenes(project->rootDirectory())) {
                if (ImGui::Selectable(file.c_str(), file == startScene_)) {
                    startScene_ = file;
                }
            }
            ImGui::EndCombo();
        }
        ImGui::Spacing();
        ImGui::TextUnformatted("Settings");
        std::string removed;
        if (ImGui::BeginTable("##settings", 3,
                              ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn("Key", ImGuiTableColumnFlags_WidthStretch, 2.0f);
            ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch, 3.0f);
            ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 60.0f);
            for (auto &[key, value] : settings_) {
                ImGui::PushID(key.c_str());
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(key.c_str());
                ImGui::TableNextColumn();
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (bool *flag = std::get_if<bool>(&value)) {
                    ImGui::Checkbox("##v", flag);
                } else if (int64_t *number = std::get_if<int64_t>(&value)) {
                    long long edit = *number;
                    if (ImGui::InputScalar("##v", ImGuiDataType_S64, &edit)) {
                        *number = edit;
                    }
                } else if (double *real = std::get_if<double>(&value)) {
                    ImGui::InputDouble("##v", real, 0.0, 0.0, "%.6g");
                } else {
                    std::string &text = std::get<std::string>(value);
                    char buffer[256];
                    std::snprintf(buffer, sizeof(buffer), "%s", text.c_str());
                    if (ImGui::InputText("##v", buffer, sizeof(buffer))) {
                        text = buffer;
                    }
                }
                ImGui::TableNextColumn();
                if (ImGui::SmallButton("Remove")) {
                    removed = key;
                }
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        if (!removed.empty()) {
            settings_.erase(removed);
        }
        if (settings_.empty()) {
            ImGui::TextDisabled("No settings. Add one below (the player reads fixedTickRate).");
        }

        ImGui::Spacing();
        ImGui::SetNextItemWidth(160.0f);
        ImGui::InputTextWithHint("##newkey", "new setting", newKey_, sizeof(newKey_));
        ImGui::SameLine();
        ImGui::SetNextItemWidth(90.0f);
        ImGui::Combo("##newtype", &newType_, "bool\0int\0number\0string\0");
        ImGui::SameLine();
        const std::string key = newKey_;
        ImGui::BeginDisabled(key.empty() || settings_.contains(key));
        if (ImGui::SmallButton("Add")) {
            settings_[key] = newType_ == 0   ? Project::SettingValue(false)
                             : newType_ == 1 ? Project::SettingValue(int64_t{0})
                             : newType_ == 2 ? Project::SettingValue(0.0)
                                             : Project::SettingValue(std::string());
            newKey_[0] = '\0';
        }
        ImGui::EndDisabled();

        ImGui::Separator();
        if (ImGui::Button("Save")) {
            std::string error;
            if (!project->setStartScene(startScene_, &error)) {
                message_ = error;
                messageIsError_ = true;
                ++saveFailures_;
            } else {
                for (const auto &[name, value] : project->settings()) {
                    if (!settings_.contains(name)) {
                        project->removeSetting(name);
                    }
                }
                for (const auto &[name, value] : settings_) {
                    project->setSetting(name, value);
                }
                if (project->save(&error)) {
                    message_ = "Saved " + project->projectFile().filename().string();
                    messageIsError_ = false;
                    ++saves_;
                    STOK_LOG_INFO(Editor, "project settings saved to {}",
                                  project->projectFile().string());
                } else {
                    message_ = error;
                    messageIsError_ = true;
                    ++saveFailures_;
                    STOK_LOG_WARN(Editor, "cannot save the project settings: {}", error);
                }
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Revert")) {
            reload_ = true;
        }
        if (!message_.empty()) {
            ImGui::SameLine();
            ImGui::TextColored(messageIsError_ ? ImVec4(1.0f, 0.5f, 0.45f, 1.0f)
                                               : ImVec4(0.55f, 0.85f, 0.55f, 1.0f),
                               "%s", message_.c_str());
        }
        ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Input")) {
            drawInput(project);
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
        }
    }
    ImGui::End();
}

void ProjectSettings::publishStats(FrameStats &stats) const {
    stats.setCounter("editor.settings.saves", saves_);
    stats.setCounter("editor.settings.save_failures", saveFailures_);
    stats.setCounter("editor.settings.input_saves", inputSaves_);
}

} // namespace stok::editor
