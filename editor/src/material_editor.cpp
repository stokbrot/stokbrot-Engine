#include "material_editor.hpp"

#include "stok/asset/material_source.hpp"
#include "stok/core/frame_stats.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/vfs.hpp"
#include "stok/render/renderer.hpp"

#include <fstream>
#include <imgui.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <utility>

STOK_DECLARE_LOG_CATEGORY(Editor)

namespace stok::editor {

namespace {

constexpr const char *MATERIAL_FOLDER = "project://assets/materials/";
constexpr size_t MAX_UNDO = 200;
constexpr const char *SLOT_NAMES[MATERIAL_TEXTURE_COUNT] = {"Base colour", "Normal", "Metallic / roughness", "Occlusion", "Emissive"};

bool plainName(const std::string &name) {
    if (name.empty() || name.size() > 64 || name.front() == '.') {
        return false;
    }
    return std::all_of(name.begin(), name.end(), [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-' || c == '.'; });
}

// the factors are linear; the preview shows them gamma encoded like the screen would
ImU32 toColor(float r, float g, float b, float a) {
    const auto encode = [](float v) { return std::pow(std::clamp(v, 0.0f, 1.0f), 1.0f / 2.2f); };
    return ImGui::ColorConvertFloat4ToU32(ImVec4(encode(r), encode(g), encode(b), std::clamp(a, 0.0f, 1.0f)));
}

std::string fileName(const std::string &path) {
    return path.substr(path.rfind('/') + 1);
}

} // namespace

MaterialEditor::MaterialEditor(Renderer &renderer, Vfs &vfs, AssetManager &assets) : renderer_(renderer), vfs_(vfs), assets_(assets) {}

bool MaterialEditor::create(const std::string &name, std::string *error) {
    STOK_PROFILE_ZONE("material create");
    const auto fail = [&](std::string text) {
        if (error != nullptr) {
            *error = std::move(text);
        }
        return false;
    };
    if (!plainName(name)) {
        return fail("The name must be a plain file name (letters, digits, _ - .).");
    }
    const std::string path = std::string(MATERIAL_FOLDER) + name + ".mat";
    if (vfs_.exists(path)) {
        return fail(name + ".mat exists already.");
    }
    MaterialData fresh;
    fresh.metallicFactor = 0.0f;
    fresh.roughnessFactor = 0.5f;
    std::string writeError;
    if (!writeSource(path, materialToJson(fresh), &writeError)) {
        return fail(writeError);
    }
    ++creates_;
    STOK_LOG_INFO(Editor, "created material {}", path);
    return open(path, error);
}

bool MaterialEditor::open(const std::string &path, std::string *error) {
    std::string problem;
    const std::optional<std::string> text = vfs_.readText(path, &problem);
    MaterialData parsed;
    if (!text || !parseMaterialJson(*text, &parsed, &problem)) {
        if (error != nullptr) {
            *error = path + ": " + problem;
        }
        return false;
    }
    path_ = path;
    data_ = saved_ = parsed;
    undo_.clear();
    redo_.clear();
    dirty_ = gestureOpen_ = false;
    message_.clear();
    previewTextures_.clear();
    showRequest_ = true;
    return true;
}

bool MaterialEditor::takeShowRequest() {
    return std::exchange(showRequest_, false);
}

bool MaterialEditor::writeSource(const std::string &path, const std::string &text, std::string *error) {
    constexpr std::string_view PREFIX = "project://";
    if (projectRoot_.empty() || path.compare(0, PREFIX.size(), PREFIX) != 0) {
        *error = "no project is open";
        return false;
    }
    const std::filesystem::path file = projectRoot_ / path.substr(PREFIX.size());
    std::error_code code;
    std::filesystem::create_directories(file.parent_path(), code);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out << text;
    out.flush();
    if (!out) {
        *error = "cannot write " + file.string();
        return false;
    }
    return true;
}

bool MaterialEditor::save() {
    STOK_PROFILE_ZONE("material save");
    if (path_.empty()) {
        return false;
    }
    std::string error;
    if (!writeSource(path_, materialToJson(data_), &error)) {
        ++saveErrors_;
        message_ = error;
        messageIsError_ = true;
        STOK_LOG_ERROR(Editor, "cannot save {}: {}", path_, error);
        return false;
    }
    saved_ = data_;
    ++saves_;
    message_ = "Saved. The background cook updates the scene.";
    messageIsError_ = false;
    return true;
}

void MaterialEditor::apply(const MaterialData &next, bool record) {
    if (next == data_) {
        return;
    }
    if (record) {
        undo_.push_back(data_);
        if (undo_.size() > MAX_UNDO) {
            undo_.erase(undo_.begin());
        }
        redo_.clear();
    }
    data_ = next;
    ++edits_;
    dirty_ = true;
}

bool MaterialEditor::setBaseColor(float r, float g, float b, float a) {
    if (path_.empty()) {
        return false;
    }
    MaterialData next = data_;
    next.baseColorFactor[0] = r;
    next.baseColorFactor[1] = g;
    next.baseColorFactor[2] = b;
    next.baseColorFactor[3] = a;
    apply(next, true);
    dirty_ = false;
    return save();
}

bool MaterialEditor::setTexture(MaterialTexture slot, Guid texture) {
    if (path_.empty() || static_cast<size_t>(slot) >= MATERIAL_TEXTURE_COUNT) {
        return false;
    }
    MaterialData next = data_;
    next.textures[static_cast<size_t>(slot)] = texture;
    apply(next, true);
    dirty_ = false;
    return save();
}

bool MaterialEditor::undo() {
    if (undo_.empty()) {
        return false;
    }
    redo_.push_back(data_);
    data_ = undo_.back();
    undo_.pop_back();
    ++undone_;
    dirty_ = false;
    return save();
}

bool MaterialEditor::redo() {
    if (redo_.empty()) {
        return false;
    }
    undo_.push_back(data_);
    data_ = redo_.back();
    redo_.pop_back();
    ++redone_;
    dirty_ = false;
    return save();
}

void MaterialEditor::drawPreview(float size) {
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(size, size));
    ImDrawList *list = ImGui::GetWindowDrawList();
    const ImVec2 center(origin.x + size * 0.5f, origin.y + size * 0.5f);
    const float radius = size * 0.45f;
    list->AddRectFilled(origin, ImVec2(origin.x + size, origin.y + size), IM_COL32(38, 40, 46, 255), 4.0f);
    const float *base = data_.baseColorFactor;
    const float metal = std::clamp(data_.metallicFactor, 0.0f, 1.0f);
    const float rough = std::clamp(data_.roughnessFactor, 0.0f, 1.0f);
    const float diffuse = 1.0f - metal; // metals have no diffuse light: their colour tints the reflection only
    constexpr int RINGS = 24;
    for (int i = 0; i < RINGS; ++i) { // from the rim to the lit spot, each ring a smaller disc moved toward the light
        const float t = static_cast<float>(i) / (RINGS - 1);
        const float r = radius * (1.0f - t * 0.82f);
        const ImVec2 at(center.x - 0.28f * radius * t, center.y - 0.32f * radius * t);
        const float lit = 0.12f + 0.88f * t;
        const float specular = std::pow(t, 2.0f + 14.0f * (1.0f - rough)) * (0.15f + 0.85f * (1.0f - rough));
        float rgb[3];
        for (int c = 0; c < 3; ++c) {
            const float tint = base[c] * (1.0f - metal) + metal * base[c]; // the specular colour of metals is the base colour
            rgb[c] = base[c] * diffuse * lit + metal * base[c] * lit * 0.5f + specular * (metal > 0.0f ? tint : 1.0f - metal) + data_.emissiveFactor[c];
        }
        list->AddCircleFilled(at, r, toColor(rgb[0], rgb[1], rgb[2], base[3]), 48);
    }
    const Guid colorTexture = data_.textures[static_cast<size_t>(MaterialTexture::BaseColor)];
    if (!colorTexture.isNull()) { // the base colour texture, flat on the disc (the real mapping is the model's)
        auto found = previewTextures_.find(colorTexture);
        if (found == previewTextures_.end() && previewTextures_.size() < 8) {
            found = previewTextures_.emplace(colorTexture, assets_.loadTexture(colorTexture)).first;
        }
        if (found != previewTextures_.end() && found->second.ready()) {
            if (const uint64_t id = renderer_.uiTextureId(found->second.gpu()); id != 0) {
                const ImU32 tint = ImGui::ColorConvertFloat4ToU32(ImVec4(std::clamp(base[0], 0.0f, 1.0f), std::clamp(base[1], 0.0f, 1.0f), std::clamp(base[2], 0.0f, 1.0f), 0.85f));
                list->AddImageRounded(ImTextureRef(static_cast<ImTextureID>(id)), ImVec2(center.x - radius, center.y - radius),
                                      ImVec2(center.x + radius, center.y + radius), ImVec2(0, 0), ImVec2(1, 1), tint, radius);
            }
        }
    }
    list->AddCircle(center, radius, IM_COL32(20, 20, 24, 255), 48, 2.0f);
}

void MaterialEditor::draw(const AssetDatabase *database) {
    STOK_PROFILE_ZONE("material panel");
    if (path_.empty()) {
        ImGui::TextDisabled("No material open.");
        ImGui::TextWrapped("Assets > Create > Material makes one; double-click a material tile to edit it.");
        return;
    }
    ImGui::TextUnformatted(path_.c_str());
    if (ImGui::Button("Undo")) {
        undo();
    }
    ImGui::SameLine();
    if (ImGui::Button("Redo")) {
        redo();
    }
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::IsAnyItemActive() && ImGui::GetIO().KeyCtrl) {
        if (ImGui::IsKeyPressed(ImGuiKey_Z)) {
            if (ImGui::GetIO().KeyShift) {
                redo();
            } else {
                undo();
            }
        } else if (ImGui::IsKeyPressed(ImGuiKey_Y)) {
            redo();
        }
    }
    drawPreview(std::min(ImGui::GetContentRegionAvail().x, 150.0f));

    MaterialData next = data_;
    bool changed = false;
    bool newStep = false;
    // The first change of a held item opens an undo step; the rest of the drag belongs to it. `whole` = a click or drop, one step by itself.
    const auto edited = [&](bool widgetChanged, bool whole = false) {
        if (!widgetChanged) {
            return;
        }
        if (!gestureOpen_) {
            newStep = true;
            gestureOpen_ = !whole;
        }
        changed = true;
    };
    edited(ImGui::ColorEdit4("Base colour (linear)", next.baseColorFactor, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_AlphaPreviewHalf));
    edited(ImGui::SliderFloat("Metallic", &next.metallicFactor, 0.0f, 1.0f));
    edited(ImGui::SliderFloat("Roughness", &next.roughnessFactor, 0.0f, 1.0f));
    edited(ImGui::ColorEdit3("Emissive", next.emissiveFactor, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR));
    int mode = static_cast<int>(next.alphaMode);
    if (ImGui::Combo("Alpha mode", &mode, "Opaque\0Mask\0Blend\0")) {
        next.alphaMode = static_cast<AlphaMode>(mode);
        edited(true, true);
    }
    if (next.alphaMode == AlphaMode::Mask) {
        edited(ImGui::SliderFloat("Alpha cutoff", &next.alphaCutoff, 0.0f, 1.0f));
    }
    edited(ImGui::Checkbox("Double sided", &next.doubleSided), true);

    ImGui::SeparatorText("Textures");
    for (size_t slot = 0; slot < MATERIAL_TEXTURE_COUNT; ++slot) {
        ImGui::PushID(static_cast<int>(slot));
        const Guid current = next.textures[slot];
        const AssetRecord *known = database != nullptr && !current.isNull() ? database->find(current) : nullptr;
        const std::string label = current.isNull() ? "(none)" : (known != nullptr ? fileName(known->path) : current.toString());
        ImGui::TextUnformatted(SLOT_NAMES[slot]);
        ImGui::SameLine(150.0f);
        if (ImGui::Button((label + "###slot").c_str(), ImVec2(180.0f, 0.0f))) {
            ImGui::OpenPopup("pick");
        }
        if (ImGui::BeginDragDropTarget()) { // a texture tile dragged from the Assets panel
            if (const ImGuiPayload *payload = ImGui::AcceptDragDropPayload("stok.asset"); payload != nullptr && payload->DataSize == sizeof(Guid)) {
                Guid dropped;
                std::memcpy(&dropped, payload->Data, sizeof(Guid));
                const AssetRecord *asset = database != nullptr ? database->find(dropped) : nullptr;
                if (asset != nullptr && asset->type == AssetType::Texture) {
                    next.textures[slot] = dropped;
                    edited(true, true);
                }
            }
            ImGui::EndDragDropTarget();
        }
        if (ImGui::BeginPopup("pick")) {
            if (ImGui::Selectable("(none)")) {
                next.textures[slot] = Guid();
                edited(true, true);
            }
            if (database != nullptr) {
                for (const AssetRecord &asset : database->report().assets) {
                    if (asset.type == AssetType::Texture && ImGui::Selectable(fileName(asset.path).c_str(), asset.guid == current)) {
                        next.textures[slot] = asset.guid;
                        edited(true, true);
                    }
                }
            }
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }
    if (changed) {
        apply(next, newStep);
    }
    if (!ImGui::IsAnyItemActive()) {
        gestureOpen_ = false;
        if (dirty_) {
            dirty_ = false;
            save();
        }
    }
    if (!message_.empty()) {
        ImGui::TextColored(messageIsError_ ? ImVec4(1.0f, 0.45f, 0.4f, 1.0f) : ImVec4(0.6f, 0.8f, 0.6f, 1.0f), "%s", message_.c_str());
    }
}

void MaterialEditor::publishStats(FrameStats &stats) const {
    stats.setCounter("editor.material.open", path_.empty() ? 0 : 1);
    stats.setCounter("editor.material.creates", creates_);
    stats.setCounter("editor.material.edits", edits_);
    stats.setCounter("editor.material.saves", saves_);
    stats.setCounter("editor.material.undone", undone_);
    stats.setCounter("editor.material.redone", redone_);
    stats.setCounter("editor.material.save_errors", saveErrors_);
}

} // namespace stok::editor
