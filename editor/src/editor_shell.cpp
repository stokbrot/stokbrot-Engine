#include "editor_shell.hpp"

#include "stok/core/frame_stats.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/version.hpp"

#include <imgui.h>
#include <imgui_internal.h> // DockBuilder: the default layout is built in code

STOK_DECLARE_LOG_CATEGORY(Editor)

namespace stok::editor {

namespace {

constexpr const char *DOCK_SPACE_NAME = "StokEditorDockSpace";

} // namespace

void EditorShell::init(const std::string &savedLayout, bool forceDefault) {
    ImGuiIO &io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable | ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigDockingWithShift = false; // dock by dragging a tab, not by holding Shift
    if (!forceDefault &&
        savedLayout.find("DockSpace ") !=
            std::string::npos) { // a saved dockspace node: the file holds a real layout
        ImGui::LoadIniSettingsFromMemory(savedLayout.c_str(), savedLayout.size());
        layoutPending_ = false;
        ++layoutsLoaded_;
        STOK_LOG_INFO(Editor, "loaded the saved window layout ({} bytes)", savedLayout.size());
    } else {
        layoutPending_ = true;
    }
}

void EditorShell::buildDefaultLayout(uint32_t dockSpaceId, float width, float height) {
    // left: hierarchy; right: inspector; bottom: assets and console as tabs; the viewport keeps the
    // middle
    ImGui::DockBuilderRemoveNode(dockSpaceId);
    ImGui::DockBuilderAddNode(dockSpaceId, ImGuiDockNodeFlags_DockSpace);
    ImGui::DockBuilderSetNodeSize(dockSpaceId, ImVec2(width, height));
    ImGuiID center = dockSpaceId;
    const ImGuiID left =
        ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, 0.18f, nullptr, &center);
    const ImGuiID right =
        ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, 0.26f, nullptr, &center);
    const ImGuiID bottom =
        ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, 0.28f, nullptr, &center);
    ImGui::DockBuilderDockWindow("Hierarchy", left);
    ImGui::DockBuilderDockWindow("Inspector", right);
    ImGui::DockBuilderDockWindow("Assets", bottom);
    ImGui::DockBuilderDockWindow("Console", bottom);
    ImGui::DockBuilderDockWindow("Performance", bottom);
    ImGui::DockBuilderDockWindow("Material", right);
    ImGui::DockBuilderDockWindow("Viewport", center);
    ImGui::DockBuilderFinish(dockSpaceId);
    ++layoutsBuilt_;
    STOK_LOG_INFO(Editor, "built the default window layout");
}

void EditorShell::drawViewportPanel(Panel &panel) {
    // no background, no padding: the whole content area is the picture, which the renderer drew
    // behind the UI
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    panel.drawnLastFrame =
        ImGui::Begin(panel.title, &panel.open,
                     ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar |
                         ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();
    if (panel.drawnLastFrame) {
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const ImVec2 size = ImGui::GetContentRegionAvail();
        viewportRect_ = {origin.x, origin.y, size.x, size.y};
        viewportHovered_ = ImGui::IsWindowHovered();
        if (panel.content) {
            panel.content(); // the toolbar and the gizmo (Task 6.5)
        }
    }
    ImGui::End();
}

void EditorShell::drawPanel(Panel &panel) {
    panel.drawnLastFrame = false;
    if (!panel.open) {
        return;
    }
    if (&panel == &panels_[VIEWPORT_PANEL]) {
        drawViewportPanel(panel);
        return;
    }
    if (std::exchange(panel.focusPending, false)) {
        ImGui::SetNextWindowFocus();
    }
    // opaque: the 6 % the default alpha lets through would show the scene behind the panels now
    // that the dockspace paints no background
    ImVec4 background = ImGui::GetStyleColorVec4(ImGuiCol_WindowBg);
    background.w = 1.0f;
    ImGui::PushStyleColor(ImGuiCol_WindowBg, background);
    panel.drawnLastFrame =
        ImGui::Begin(panel.title, &panel.open); // false: collapsed, or a tab behind another
    ImGui::PopStyleColor();
    if (panel.drawnLastFrame) {
        if (panel.content) {
            panel.content();
        } else {
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            ImGui::TextWrapped("%s", panel.hint);
            ImGui::PopStyleColor();
        }
    }
    ImGui::End();
}

void EditorShell::setPanelContent(std::string_view title, std::function<void()> content) {
    for (Panel &panel : panels_) {
        if (title == panel.title) {
            panel.content = std::move(content);
            return;
        }
    }
}

bool EditorShell::openPanel(std::string_view title) {
    for (Panel &panel : panels_) {
        if (title == panel.title) {
            panel.open = true;
            panel.focusPending = true;
            return true;
        }
    }
    return false;
}

void EditorShell::drawMenuBar() {
    if (!ImGui::BeginMainMenuBar()) {
        return;
    }
    const bool savePressed =
        saveHandler_ && !ImGui::GetIO().WantTextInput &&
        ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_S, ImGuiInputFlags_RouteGlobal);
    if (savePressed) {
        saveHandler_();
    }
    if (ImGui::BeginMenu("File")) {
        if (fileMenu_) {
            fileMenu_(); // New Scene, Open Scene, Save As (Task 13.2)
        }
        if (ImGui::MenuItem("Save Scene", "Ctrl+S", false, static_cast<bool>(saveHandler_))) {
            saveHandler_();
        }
        if (ImGui::MenuItem("Project Settings...", nullptr, false, hasProject())) {
            projectSettingsRequested_ = true;
        }
        if (ImGui::MenuItem("Close Project")) {
            closeProjectRequested_ = true;
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Exit", "Alt+F4")) {
            closeRequested_ = true;
            ++exitRequests_;
        }
        ImGui::EndMenu();
    }
    if (editMenu_) {
        editMenu_();
    }
    if (codeMenu_) {
        codeMenu_();
    }
    if (ImGui::BeginMenu("View")) {
        for (Panel &panel : panels_) {
            ImGui::MenuItem(panel.title, nullptr, &panel.open);
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Reset Layout")) {
            layoutPending_ = true;
            for (Panel &panel : panels_) {
                panel.open = true;
            }
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Help")) {
        if (ImGui::MenuItem("About")) {
            showAbout_ = true;
        }
        ImGui::EndMenu();
    }
    ImGui::EndMainMenuBar();
}

void EditorShell::drawStatusBar() {
    const ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_MenuBar;
    const float height = ImGui::GetFrameHeight();
    if (ImGui::BeginViewportSideBar("##StatusBar", ImGui::GetMainViewport(), ImGuiDir_Down, height,
                                    flags)) {
        if (ImGui::BeginMenuBar()) {
            ImGui::TextUnformatted(projectName_.empty() ? "No project open" : projectName_.c_str());
            if (statusProvider_) {
                const auto [text, isError] = statusProvider_();
                if (!text.empty()) {
                    ImGui::SameLine();
                    ImGui::TextDisabled("|");
                    ImGui::SameLine();
                    if (isError) {
                        ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.35f, 1.0f), "%s", text.c_str());
                    } else {
                        ImGui::TextUnformatted(text.c_str());
                    }
                }
            }
            const std::string right =
                std::string("Stokbrot Engine ") +
                engineVersion(); // frame times belong to the stats panel (Task 6.8)
            ImGui::SameLine(ImGui::GetWindowWidth() - ImGui::CalcTextSize(right.c_str()).x -
                            ImGui::GetStyle().WindowPadding.x * 2.0f);
            ImGui::TextDisabled("%s", right.c_str());
            ImGui::EndMenuBar();
        }
    }
    ImGui::End();
}

void EditorShell::draw() {
    STOK_PROFILE_ZONE("editor shell");
    ++frames_;
    drawMenuBar();
    drawStatusBar();

    ImGuiViewport *viewport = ImGui::GetMainViewport();
    const ImGuiID dockSpaceId = ImGui::GetID(DOCK_SPACE_NAME);
    // The middle stays see-through for the scene. PassthruCentralNode only does that while the
    // central node is EMPTY: the Viewport panel is docked there, so the dockspace would paint
    // ImGuiCol_WindowBg (alpha 0.94) over the whole picture and the scene looked like a ghost
    // behind a gray veil. Every docked panel draws its own background, so the dockspace's own one
    // is switched off.
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::DockSpaceOverViewport(dockSpaceId, viewport, ImGuiDockNodeFlags_PassthruCentralNode);
    ImGui::PopStyleColor();
    if (layoutPending_) {
        buildDefaultLayout(dockSpaceId, viewport->WorkSize.x, viewport->WorkSize.y);
        layoutPending_ = false;
    }

    panelsVisible_ = 0;
    viewportRect_ = {};
    viewportHovered_ = false;
    for (Panel &panel : panels_) {
        drawPanel(panel);
        panelsVisible_ += panel.drawnLastFrame ? 1 : 0;
    }

    if (overlay_) {
        overlay_();
    }
    if (showAbout_) {
        ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        if (ImGui::Begin("About Stokbrot Editor", &showAbout_,
                         ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoDocking)) {
            ImGui::Text("Stokbrot Engine %s", engineVersion());
            ImGui::TextDisabled("Vulkan 1.3, SDL3, EnTT, Dear ImGui (docking)");
        }
        ImGui::End();
    }

    ImGuiIO &io = ImGui::GetIO();
    if (io.WantSaveIniSettings) { // a window was moved, resized or docked; ImGui waits a few
                                  // seconds after the last change
        io.WantSaveIniSettings = false;
        layoutDirty_ = true;
    }
}

std::optional<std::string> EditorShell::takeLayoutToSave(bool force) {
    if (frames_ == 0 ||
        (!layoutDirty_ && !force)) { // a layout is only worth saving once the workspace was drawn
                                     // (not while the project browser showed)
        return std::nullopt;
    }
    layoutDirty_ = false;
    ++layoutsSaved_;
    return std::string(ImGui::SaveIniSettingsToMemory());
}

void EditorShell::publishStats(FrameStats &stats) const {
    stats.setCounter("editor.frames", frames_);
    stats.setCounter("editor.panels.visible", panelsVisible_);
    stats.setCounter("editor.layout.built", layoutsBuilt_);
    stats.setCounter("editor.layout.loaded", layoutsLoaded_);
    stats.setCounter("editor.layout.saved", layoutsSaved_);
    stats.setCounter("editor.menu.exit_requests", exitRequests_);
}

} // namespace stok::editor
