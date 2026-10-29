#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace stok {
class FrameStats;
}

namespace stok::editor {

// The editor's window: a dockspace over the whole target with a main menu, a status bar and the
// dockable panels (Task 6.1). The Viewport shows the scene (Task 6.2); Hierarchy, Inspector, Assets
// and Console are empty frames until Tasks 6.3 to 6.8.
//
//   shell.init(savedLayoutText);            // once, after the renderer made the ImGui context
//   renderView.ui = [&] { shell.draw(); };  // every frame
//   if (auto text = shell.takeLayoutToSave()) write(text);
//
// The layout (which panel sits where) is ImGui's ini text, kept by the caller in
// user://editor_layout.ini.
class EditorShell {
public:
    static constexpr int PANEL_COUNT = 7;
    static constexpr int VIEWPORT_PANEL = 1; // index in panels_

    // Turns docking on and loads a saved layout. An empty or unusable text (or `forceDefault`)
    // means the default layout is built on the first frame.
    void init(const std::string &savedLayout, bool forceDefault);

    // Builds this frame's UI. The ImGui context of the renderer must be current (it is inside
    // RenderView::ui).
    void draw();

    // The open project's name; empty = none (the caller then shows the project browser instead of
    // the shell).
    void setProjectName(std::string name) { projectName_ = std::move(name); }
    bool hasProject() const { return !projectName_.empty(); }
    bool closeRequested() const { return closeRequested_; }
    // File > Close Project was chosen; true once, then cleared.
    bool takeCloseProjectRequest() { return std::exchange(closeProjectRequested_, false); }

    // The layout text when it changed since the last call (ImGui marks it a few seconds after a
    // window was moved or docked), or always with `force` (at exit). Between frames, with the ImGui
    // context current.
    std::optional<std::string> takeLayoutToSave(bool force = false);

    // Task 6.2: where the Viewport panel's picture goes, in pixels of the render target (row 0 at
    // the top), as of the last draw(). The panel has no background: the scene is rendered into the
    // whole target behind the UI (decision 042) and shows through here. valid() is false until the
    // panel was drawn with some area (closed, collapsed or hidden behind another tab).
    struct ViewportRect {
        float x = 0.0f, y = 0.0f, width = 0.0f, height = 0.0f;
        bool valid() const { return width >= 1.0f && height >= 1.0f; }
    };
    const ViewportRect &viewportRect() const { return viewportRect_; }
    // The pointer is over the Viewport panel itself (not a window in front of it): the editor
    // camera may start a drag.
    bool viewportHovered() const { return viewportHovered_; }

    // Task 6.3: what a panel shows instead of its hint; an empty function gives the hint back.
    // `title` is the panel's title ("Hierarchy", "Inspector"). The function runs inside the panel's
    // ImGui window every frame it is visible.
    void setPanelContent(std::string_view title, std::function<void()> content);
    // Task 10.0: makes a closed panel visible (cvar perf.panel opens the Performance panel at
    // startup); false for an unknown title.
    bool openPanel(std::string_view title);
    // Task 6.8: File > Project Settings... (only with a project open); true once per choice.
    bool takeProjectSettingsRequest() { return std::exchange(projectSettingsRequested_, false); }
    // Windows drawn every frame after the panels (the Project Settings window); empty = none.
    void setOverlay(std::function<void()> draw) { overlay_ = std::move(draw); }
    // Task 6.4: a menu the open project adds to the menu bar after File (it draws its own
    // BeginMenu); empty = none.
    void setEditMenu(std::function<void()> draw) { editMenu_ = std::move(draw); }
    // U7: the Code menu (New Component, Build Code, Open Code Folder), drawn after Edit; it draws its own BeginMenu; empty = none.
    void setCodeMenu(std::function<void()> draw) { codeMenu_ = std::move(draw); }
    // Editor round 1: File > Save Scene (Ctrl+S) calls this; empty = the item is disabled.
    // Task 13.2: extra items at the top of the File menu (New Scene, Open Scene, Save As, Play in
    // Player); empty = none.
    void setFileMenu(std::function<void()> draw) { fileMenu_ = std::move(draw); }
    // The close request was answered with Cancel (the unsaved-changes window): the editor goes on.
    void cancelClose() { closeRequested_ = false; }
    void setSaveHandler(std::function<void()> save) { saveHandler_ = std::move(save); }
    // Editor round 1: a message for the status bar (the background cook: "Cooking...", "Cooked
    // crate.gltf", an error); returns {text, isError}. Empty = none.
    void setStatusProvider(std::function<std::pair<std::string, bool>()> provider) {
        statusProvider_ = std::move(provider);
    }

    // editor.frames, editor.panels.visible (drawn this frame), editor.layout.built / .loaded /
    // .saved, editor.menu.exit_requests
    void publishStats(FrameStats &stats) const;

private:
    struct Panel {
        const char *title;
        const char *hint; // what will live here
        bool open = true;
        bool drawnLastFrame = false;
        bool focusPending = false;     // openPanel(): bring the tab to the front once
        std::function<void()> content; // replaces the hint
    };

    void buildDefaultLayout(uint32_t dockSpaceId, float width, float height);
    void drawMenuBar();
    void drawStatusBar();
    void drawPanel(Panel &panel);
    void drawViewportPanel(Panel &panel);

    std::array<Panel, PANEL_COUNT> panels_ = {{
        {"Hierarchy", "The entity tree of the scene (Task 6.3)."},
        {"Viewport", "The scene as the editor camera sees it."},
        {"Inspector",
         "The components of the selected entity, generated from reflection (Task 6.3)."},
        {"Assets", "The project's folders and assets with thumbnails (Task 6.6)."},
        {"Console", "The log with filters, cvars and stats (Task 6.8)."},
        {"Performance", "CPU and GPU frame times, GPU passes and benchmarks (Task 10.0).", false},
        {"Material", "Edits one material: PBR parameters, textures, preview (Task 13.7).", false},
    }};
    std::function<std::pair<std::string, bool>()> statusProvider_;
    std::string projectName_;
    bool layoutPending_ = true; // build the default layout in the next draw()
    bool layoutDirty_ = false;
    bool closeRequested_ = false;
    bool closeProjectRequested_ = false;
    std::function<void()> editMenu_;
    std::function<void()> codeMenu_;
    std::function<void()> fileMenu_;
    std::function<void()> saveHandler_;
    std::function<void()> overlay_;
    bool projectSettingsRequested_ = false;
    bool showAbout_ = false;
    ViewportRect viewportRect_;
    bool viewportHovered_ = false;

    int64_t frames_ = 0;
    int64_t layoutsBuilt_ = 0;
    int64_t layoutsLoaded_ = 0;
    int64_t layoutsSaved_ = 0;
    int64_t exitRequests_ = 0;
    int64_t panelsVisible_ = 0;
};

} // namespace stok::editor
