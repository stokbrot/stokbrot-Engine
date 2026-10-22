#include "project_browser.hpp"

#include "stok/core/frame_stats.hpp"
#include "stok/core/profile.hpp"

#include <imgui.h>

#include <algorithm>
#include <cstring>
#include <sstream>

namespace stok::editor {

namespace fs = std::filesystem;

namespace {

void copyInto(char *buffer, size_t size, const std::string &text) {
    const size_t length = std::min(text.size(), size - 1);
    std::memcpy(buffer, text.data(), length);
    buffer[length] = '\0';
}

} // namespace

void ProjectBrowser::setTemplates(std::vector<TemplateInfo> templates) {
    templates_ = std::move(templates);
    templateIndex_ = 0;
}

void ProjectBrowser::setRecent(std::vector<fs::path> projectFiles) {
    recent_ = std::move(projectFiles);
    recentNames_.clear();
    for (const fs::path &file : recent_) {
        recentNames_.push_back(file.stem().string());
    }
}

void ProjectBrowser::setDefaultParent(const fs::path &parent) { copyInto(parent_, sizeof(parent_), parent.string()); }

BrowserAction ProjectBrowser::draw() {
    STOK_PROFILE_ZONE("project browser");
    ++frames_;
    BrowserAction action;
    const ImGuiViewport *viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->WorkPos);
    ImGui::SetNextWindowSize(viewport->WorkSize);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoBringToFrontOnFocus;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(32.0f, 24.0f));
    ImGui::Begin("Project Browser", nullptr, flags);
    ImGui::PopStyleVar();

    ImGui::PushFont(nullptr, ImGui::GetFontSize() * 1.6f);
    ImGui::TextUnformatted("Stokbrot Editor");
    ImGui::PopFont();
    ImGui::TextDisabled("Open a project or start a new one from a template.");
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    const float columnWidth = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;

    ImGui::BeginChild("recent", ImVec2(columnWidth, 0.0f));
    ImGui::TextUnformatted("Recent projects");
    ImGui::Spacing();
    if (recent_.empty()) {
        ImGui::TextDisabled("Nothing opened yet.");
    }
    for (size_t i = 0; i < recent_.size(); ++i) {
        const bool exists = fs::exists(recent_[i]);
        ImGui::PushID(static_cast<int>(i));
        if (!exists) {
            ImGui::BeginDisabled();
        }
        if (ImGui::Selectable(recentNames_[i].c_str(), false, ImGuiSelectableFlags_AllowDoubleClick) && ImGui::IsMouseDoubleClicked(0)) {
            action = {.kind = BrowserAction::Kind::Open, .path = recent_[i]};
        }
        ImGui::TextDisabled("%s%s", recent_[i].string().c_str(), exists ? "" : "  (missing)");
        if (!exists) {
            ImGui::EndDisabled();
        }
        ImGui::PopID();
        ImGui::Spacing();
    }
    ImGui::Separator();
    ImGui::Spacing();
    ImGui::TextUnformatted("Open a project");
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputTextWithHint("##open_path", "path to a .stokproj or a project folder", openPath_, sizeof(openPath_));
    ImGui::BeginDisabled(openPath_[0] == '\0');
    if (ImGui::Button("Open")) {
        action = {.kind = BrowserAction::Kind::Open, .path = fs::path(openPath_)};
    }
    ImGui::EndDisabled();
    ImGui::EndChild();

    ImGui::SameLine();
    ImGui::BeginChild("create", ImVec2(0.0f, 0.0f));
    ImGui::TextUnformatted("New project");
    ImGui::Spacing();
    ImGui::TextDisabled("Template");
    ImGui::SetNextItemWidth(-1.0f);
    const char *preview = templates_.empty() ? "(no templates found)" : templates_[static_cast<size_t>(templateIndex_)].name.c_str();
    if (ImGui::BeginCombo("##template", preview)) {
        for (size_t i = 0; i < templates_.size(); ++i) {
            if (ImGui::Selectable(templates_[i].name.c_str(), static_cast<int>(i) == templateIndex_)) {
                templateIndex_ = static_cast<int>(i);
            }
        }
        ImGui::EndCombo();
    }
    if (!templates_.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        ImGui::TextWrapped("%s", templates_[static_cast<size_t>(templateIndex_)].description.c_str());
        ImGui::PopStyleColor();
    }
    ImGui::Spacing();
    ImGui::TextDisabled("Name");
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputText("##name", name_, sizeof(name_));
    ImGui::TextDisabled("Location");
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputText("##location", parent_, sizeof(parent_));
    std::string why;
    const bool nameOk = isValidProjectName(name_, &why);
    if (!nameOk) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.45f, 0.40f, 1.0f));
        ImGui::TextWrapped("%s", why.c_str());
        ImGui::PopStyleColor();
    } else {
        ImGui::TextDisabled("Creates %s", (fs::path(parent_) / name_).string().c_str());
    }
    ImGui::Spacing();
    ImGui::BeginDisabled(!nameOk || templates_.empty() || parent_[0] == '\0');
    if (ImGui::Button("Create project")) {
        action = {.kind = BrowserAction::Kind::Create,
                  .name = name_,
                  .templateId = templates_[static_cast<size_t>(templateIndex_)].id,
                  .parent = fs::path(parent_)};
    }
    ImGui::EndDisabled();
    ImGui::EndChild();

    if (!message_.empty()) {
        ImGui::SetCursorPosY(ImGui::GetWindowHeight() - ImGui::GetTextLineHeightWithSpacing() * 2.0f);
        ImGui::PushStyleColor(ImGuiCol_Text, messageIsError_ ? ImVec4(0.95f, 0.45f, 0.40f, 1.0f) : ImGui::GetStyleColorVec4(ImGuiCol_Text));
        ImGui::TextWrapped("%s", message_.c_str());
        ImGui::PopStyleColor();
    }
    ImGui::End();
    return action;
}

void ProjectBrowser::publishStats(FrameStats &stats) const {
    stats.setCounter("editor.browser.frames", frames_);
    stats.setCounter("editor.browser.templates", static_cast<int64_t>(templates_.size()));
    stats.setCounter("editor.browser.recent", static_cast<int64_t>(recent_.size()));
}

std::vector<fs::path> parseRecentProjects(const std::string &text) {
    std::vector<fs::path> projects;
    std::istringstream lines(text);
    for (std::string line; std::getline(lines, line) && projects.size() < MAX_RECENT_PROJECTS;) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
            line.pop_back();
        }
        if (!line.empty() && std::find(projects.begin(), projects.end(), fs::path(line)) == projects.end()) {
            projects.emplace_back(line);
        }
    }
    return projects;
}

std::string formatRecentProjects(const std::vector<fs::path> &projects) {
    std::string text;
    for (const fs::path &project : projects) {
        text += project.string() + "\n";
    }
    return text;
}

void rememberProject(std::vector<fs::path> *recent, const fs::path &projectFile) {
    recent->erase(std::remove(recent->begin(), recent->end(), projectFile), recent->end());
    recent->insert(recent->begin(), projectFile);
    if (recent->size() > MAX_RECENT_PROJECTS) {
        recent->resize(MAX_RECENT_PROJECTS);
    }
}

} // namespace stok::editor
