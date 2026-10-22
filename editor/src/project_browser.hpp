#pragma once

#include "project_templates.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace stok {
class FrameStats;
}

namespace stok::editor {

// What the user asked for on the start screen. The caller does it (it owns the file system mounts) and reports back with setMessage().
struct BrowserAction {
    enum class Kind { None, Open, Create };
    Kind kind = Kind::None;
    std::filesystem::path path;      // Open: a .stokproj or a folder holding one
    std::string name;                // Create: the new project's name
    std::string templateId;          // Create
    std::filesystem::path parent;    // Create: the folder the project folder goes into
};

// The start screen (Task 6.1): the recent projects, a path to open, and a form to create a project from a template. Immediate mode: draw()
// builds one frame inside RenderView::ui and returns what was clicked.
class ProjectBrowser {
  public:
    void setTemplates(std::vector<TemplateInfo> templates);
    void setRecent(std::vector<std::filesystem::path> projectFiles); // newest first
    void setDefaultParent(const std::filesystem::path &parent);
    void setMessage(std::string text, bool isError) {
        message_ = std::move(text);
        messageIsError_ = isError;
    }

    BrowserAction draw();

    // editor.browser.frames, editor.browser.templates, editor.browser.recent
    void publishStats(FrameStats &stats) const;

  private:
    std::vector<TemplateInfo> templates_;
    std::vector<std::filesystem::path> recent_;
    std::vector<std::string> recentNames_; // what the list shows: the folder name, or the path when it is not a project file
    char name_[65] = "NewProject";
    char parent_[512] = "";
    char openPath_[512] = "";
    int templateIndex_ = 0;
    std::string message_;
    bool messageIsError_ = false;
    int64_t frames_ = 0;
};

// user://recent_projects.txt: one project file per line, newest first, at most MAX_RECENT_PROJECTS.
inline constexpr size_t MAX_RECENT_PROJECTS = 10;
std::vector<std::filesystem::path> parseRecentProjects(const std::string &text);
std::string formatRecentProjects(const std::vector<std::filesystem::path> &projects);
// Moves (or adds) `projectFile` to the front; the list keeps its limit.
void rememberProject(std::vector<std::filesystem::path> *recent, const std::filesystem::path &projectFile);

} // namespace stok::editor
