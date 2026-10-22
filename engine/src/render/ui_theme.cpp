#include "stok/render/ui_theme.hpp"

#include <imgui.h>

namespace stok {

void applyUiTheme() {
    ImGuiStyle &style = ImGui::GetStyle();
    style.WindowRounding = 4.0f;
    style.ChildRounding = 4.0f;
    style.FrameRounding = 3.0f;
    style.PopupRounding = 4.0f;
    style.GrabRounding = 3.0f;
    style.ScrollbarRounding = 4.0f;
    style.TabRounding = 3.0f;
    style.WindowBorderSize = 0.0f;
    style.FrameBorderSize = 0.0f;
    style.PopupBorderSize = 1.0f;
    style.WindowPadding = ImVec2(8.0f, 8.0f);
    style.FramePadding = ImVec2(6.0f, 3.0f);
    style.ItemSpacing = ImVec2(6.0f, 4.0f);

    const ImVec4 background(0.10f, 0.11f, 0.13f, 0.94f);
    const ImVec4 panel(0.15f, 0.16f, 0.19f, 1.00f);
    const ImVec4 panelHovered(0.21f, 0.23f, 0.27f, 1.00f);
    const ImVec4 panelActive(0.26f, 0.28f, 0.33f, 1.00f);
    const ImVec4 accent(0.96f, 0.55f, 0.13f, 1.00f);
    const ImVec4 accentHovered(1.00f, 0.66f, 0.30f, 1.00f);
    const ImVec4 accentActive(0.85f, 0.45f, 0.06f, 1.00f);
    const ImVec4 text(0.90f, 0.91f, 0.93f, 1.00f);
    const ImVec4 textDisabled(0.50f, 0.52f, 0.56f, 1.00f);

    ImVec4 *colors = style.Colors;
    colors[ImGuiCol_Text] = text;
    colors[ImGuiCol_TextDisabled] = textDisabled;
    colors[ImGuiCol_WindowBg] = background;
    colors[ImGuiCol_ChildBg] = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    colors[ImGuiCol_PopupBg] = ImVec4(0.12f, 0.13f, 0.15f, 0.98f);
    colors[ImGuiCol_Border] = ImVec4(0.28f, 0.30f, 0.34f, 1.00f);
    colors[ImGuiCol_FrameBg] = panel;
    colors[ImGuiCol_FrameBgHovered] = panelHovered;
    colors[ImGuiCol_FrameBgActive] = panelActive;
    colors[ImGuiCol_TitleBg] = ImVec4(0.08f, 0.09f, 0.10f, 1.00f);
    colors[ImGuiCol_TitleBgActive] = ImVec4(0.12f, 0.13f, 0.15f, 1.00f);
    colors[ImGuiCol_TitleBgCollapsed] = ImVec4(0.08f, 0.09f, 0.10f, 0.75f);
    colors[ImGuiCol_MenuBarBg] = panel;
    colors[ImGuiCol_ScrollbarBg] = ImVec4(0.0f, 0.0f, 0.0f, 0.25f);
    colors[ImGuiCol_ScrollbarGrab] = panelActive;
    colors[ImGuiCol_ScrollbarGrabHovered] = accentHovered;
    colors[ImGuiCol_ScrollbarGrabActive] = accent;
    colors[ImGuiCol_CheckMark] = accent;
    colors[ImGuiCol_SliderGrab] = accent;
    colors[ImGuiCol_SliderGrabActive] = accentActive;
    colors[ImGuiCol_Button] = panelActive;
    colors[ImGuiCol_ButtonHovered] = accentHovered;
    colors[ImGuiCol_ButtonActive] = accentActive;
    colors[ImGuiCol_Header] = panelActive;
    colors[ImGuiCol_HeaderHovered] = panelHovered;
    colors[ImGuiCol_HeaderActive] = accent;
    colors[ImGuiCol_Separator] = ImVec4(0.28f, 0.30f, 0.34f, 1.00f);
    colors[ImGuiCol_SeparatorHovered] = accentHovered;
    colors[ImGuiCol_SeparatorActive] = accent;
    colors[ImGuiCol_ResizeGrip] = ImVec4(0.28f, 0.30f, 0.34f, 0.50f);
    colors[ImGuiCol_ResizeGripHovered] = accentHovered;
    colors[ImGuiCol_ResizeGripActive] = accent;
    colors[ImGuiCol_Tab] = panel;
    colors[ImGuiCol_TabHovered] = accentHovered;
    colors[ImGuiCol_TabSelected] = panelActive;
    colors[ImGuiCol_TabSelectedOverline] = accent;
    colors[ImGuiCol_TabDimmed] = ImVec4(0.11f, 0.12f, 0.14f, 1.00f);
    colors[ImGuiCol_TabDimmedSelected] = panelHovered;
    colors[ImGuiCol_TabDimmedSelectedOverline] = ImVec4(accent.x, accent.y, accent.z, 0.50f);
    colors[ImGuiCol_DockingPreview] = ImVec4(accent.x, accent.y, accent.z, 0.40f);
    colors[ImGuiCol_DockingEmptyBg] = ImVec4(0.08f, 0.09f, 0.10f, 1.00f);
    colors[ImGuiCol_PlotLines] = ImVec4(0.55f, 0.75f, 0.95f, 1.00f);
    colors[ImGuiCol_PlotLinesHovered] = accentHovered;
    colors[ImGuiCol_PlotHistogram] = accent;
    colors[ImGuiCol_PlotHistogramHovered] = accentHovered;
    colors[ImGuiCol_TextSelectedBg] = ImVec4(accent.x, accent.y, accent.z, 0.35f);
}

} // namespace stok
