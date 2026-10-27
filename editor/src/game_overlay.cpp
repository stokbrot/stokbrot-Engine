#include "game_overlay.hpp"

#include "stok/core/frame_stats.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"

#include <imgui.h>

#include <algorithm>

STOK_DECLARE_LOG_CATEGORY(Editor)

namespace stok::editor {

game::Gameplay::UiBackend GameOverlay::backend() {
    game::Gameplay::UiBackend backend;
    backend.show = [this](std::string_view document) {
        ++calls_;
        Document &doc = documents_[std::string(document)];
        if (!doc.shown) {
            STOK_LOG_INFO(Editor, "game ui: show {}", document);
        }
        doc.shown = true;
    };
    backend.hide = [this](std::string_view document) {
        ++calls_;
        documents_[std::string(document)].shown = false;
    };
    backend.setText = [this](std::string_view document, std::string_view element,
                             std::string_view text) {
        ++calls_;
        Document &doc = documents_[std::string(document)];
        const std::string id(element);
        if (!doc.texts.count(id)) {
            doc.order.push_back(id);
        }
        doc.texts[id] = std::string(text);
    };
    backend.setValue = [this](std::string_view document, std::string_view element, float fraction) {
        ++calls_;
        documents_[std::string(document)].values[std::string(element)] = fraction;
    };
    return backend;
}

void GameOverlay::clear() {
    documents_.clear();
}

void GameOverlay::draw() {
    STOK_PROFILE_ZONE("game overlay");
    const ImVec2 origin = ImGui::GetWindowPos();
    const ImVec2 size = ImGui::GetWindowSize();
    ImDrawList *list = ImGui::GetWindowDrawList();
    float topY = origin.y + 44.0f; // below the toolbar
    float bottomY = origin.y + size.y - 24.0f;
    for (const auto &[name, doc] : documents_) {
        if (!doc.shown) {
            continue;
        }
        std::vector<std::string> lines;
        for (const std::string &id : doc.order) {
            const std::string &text = doc.texts.at(id);
            if (!text.empty()) {
                lines.push_back(text);
            }
        }
        if (lines.empty() && doc.values.empty()) {
            continue;
        }
        float width = 120.0f;
        for (const std::string &line : lines) {
            width = std::max(width, ImGui::CalcTextSize(line.c_str()).x);
        }
        const float lineHeight = ImGui::GetTextLineHeightWithSpacing();
        const float height = static_cast<float>(lines.size()) * lineHeight +
                             static_cast<float>(doc.values.size()) * 10.0f + 12.0f;
        const bool bottom = name == "prompt" || name == "hint";
        const float x = origin.x + (size.x - width) * 0.5f - 8.0f;
        const float y = bottom ? bottomY - height : topY;
        list->AddRectFilled(ImVec2(x, y), ImVec2(x + width + 16.0f, y + height),
                            IM_COL32(15, 15, 20, 200), 4.0f);
        list->AddRect(ImVec2(x, y), ImVec2(x + width + 16.0f, y + height),
                      IM_COL32(230, 230, 240, 160), 4.0f);
        float cursor = y + 6.0f;
        for (const std::string &line : lines) {
            list->AddText(ImVec2(x + 8.0f, cursor), IM_COL32(245, 245, 250, 255), line.c_str());
            cursor += lineHeight;
        }
        for (const auto &[id, fraction] : doc.values) {
            const float f = std::clamp(fraction, 0.0f, 1.0f);
            list->AddRectFilled(ImVec2(x + 8.0f, cursor), ImVec2(x + 8.0f + width, cursor + 6.0f),
                                IM_COL32(60, 60, 70, 255));
            list->AddRectFilled(ImVec2(x + 8.0f, cursor),
                                ImVec2(x + 8.0f + width * f, cursor + 6.0f),
                                IM_COL32(220, 70, 60, 255));
            cursor += 10.0f;
        }
        if (bottom) {
            bottomY = y - 6.0f;
        } else {
            topY = y + height + 6.0f;
        }
    }
}

void GameOverlay::publishStats(FrameStats &stats) const {
    stats.setCounter("editor.overlay.calls", calls_);
    int64_t shown = 0;
    for (const auto &entry : documents_) {
        shown += entry.second.shown ? 1 : 0;
    }
    stats.setCounter("editor.overlay.documents", shown);
}

std::vector<std::string> GameOverlay::describe() const {
    std::vector<std::string> out;
    for (const auto &[name, doc] : documents_) {
        if (doc.shown) {
            for (const auto &[id, text] : doc.texts) {
                out.push_back(name + "/" + id + "=" + text);
            }
            if (doc.texts.empty()) {
                out.push_back(name);
            }
        }
    }
    return out;
}

} // namespace stok::editor
