#include "asset_browser.hpp"

#include "asset_filter.hpp"
#include "file_ops.hpp"

#include "stok/asset/cooked_asset.hpp"

#include "stok/core/frame_stats.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/vfs.hpp"
#include "stok/render/renderer.hpp"

#include <imgui.h>

#include <algorithm>
#include <filesystem>
#include <unordered_set>

STOK_DECLARE_LOG_CATEGORY(Editor)

namespace stok::editor {

namespace {

constexpr const char *ASSET_ROOT = "project://assets";

ImU32 tileColor(AssetType type) {
    switch (type) {
    case AssetType::Model: return IM_COL32(52, 82, 120, 255);
    case AssetType::Texture: return IM_COL32(60, 60, 66, 255);
    case AssetType::Material: return IM_COL32(110, 70, 60, 255);
    }
    return IM_COL32(60, 60, 66, 255);
}

const char *tileWord(AssetType type) {
    switch (type) {
    case AssetType::Model: return "MODEL";
    case AssetType::Texture: return "TEXTURE";
    case AssetType::Material: return "MATERIAL";
    }
    return "";
}

} // namespace

AssetBrowser::AssetBrowser(Renderer &renderer, Vfs &vfs, AssetManager &assets, SceneEditing &editing)
    : renderer_(renderer), vfs_(vfs), assets_(assets), editing_(editing) {
    refresh();
}

void AssetBrowser::refresh() {
    STOK_PROFILE_ZONE("asset browser scan");
    thumbnails_.clear();
    const ScanReport &report = database_.scan(vfs_, ASSET_ROOT, false);
    ++refreshes_;
    message_.clear();
    uncooked_.clear();
    missingMetas_ = report.missingMetas.size();
    for (const AssetRecord &record : report.assets) {
        if (database_.needsCook(vfs_, record.guid)) {
            uncooked_.insert(record.guid);
        }
    }
    if (!report.missingMetas.empty()) {
        message_ = std::to_string(report.missingMetas.size()) + " file(s) have no .meta yet (the background cook creates them)";
    }
    STOK_LOG_INFO(Editor, "asset browser: {} assets in {}", database_.size(), ASSET_ROOT);
}

void AssetBrowser::addToScene(const AssetRecord &record) {
    const Entity entity = editing_.createEntity(assetFileName(record.path));
    std::string error;
    if (!editing_.addComponent(entity, "MeshRenderer", &error) || !editing_.setField(entity, "MeshRenderer", "model", record.guid, &error)) {
        message_ = error;
        return;
    }
    editing_.select(entity);
    ++addedToScene_;
}

void AssetBrowser::setCookStatus(bool running, std::string text, bool error) {
    cookRunning_ = running;
    cookText_ = std::move(text);
    cookError_ = error;
}

void AssetBrowser::setCookProgress(std::string text, double fraction) {
    cookProgress_ = std::move(text);
    cookFraction_ = fraction;
}

void AssetBrowser::setCookActions(std::function<void()> cancel, std::function<void()> cookNow) {
    cancelCook_ = std::move(cancel);
    cookNow_ = std::move(cookNow);
}

void AssetBrowser::drawCreateItems() {
    if (create_.newUiDocument && ImGui::MenuItem("UI Document...")) {
        wantUiDialog_ = true;
        uiError_.clear();
    }
    if (create_.newMaterial && ImGui::MenuItem("Material...")) {
        wantMaterialDialog_ = true;
        materialError_.clear();
    }
    if (create_.newScene && ImGui::MenuItem("Scene...")) {
        create_.newScene();
    }
    if (create_.newComponent && ImGui::MenuItem("C++ Component...")) {
        create_.newComponent();
    }
}

void AssetBrowser::drawCreateDialog() {
    if (wantMaterialDialog_) {
        ImGui::OpenPopup("New Material");
        wantMaterialDialog_ = false;
        materialName_[0] = 0;
    }
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("New Material", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("Name (e.g. red_metal):");
        ImGui::SetNextItemWidth(300.0f);
        if (ImGui::IsWindowAppearing()) {
            ImGui::SetKeyboardFocusHere();
        }
        const bool entered = ImGui::InputText("##matname", materialName_, sizeof(materialName_), ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::TextDisabled("Writes assets/materials/<name>.mat and opens the Material panel.");
        bool close = false;
        if (ImGui::Button("Create", ImVec2(100, 0)) || entered) {
            close = create_.newMaterial && create_.newMaterial(materialName_, &materialError_);
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(100, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            close = true;
        }
        if (!materialError_.empty()) {
            ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f), "%s", materialError_.c_str());
        }
        if (close) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    if (wantUiDialog_) {
        ImGui::OpenPopup("New UI Document");
        wantUiDialog_ = false;
        uiName_[0] = '\0';
    }
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal("New UI Document", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        return;
    }
    ImGui::TextUnformatted("Name (e.g. main_menu):");
    ImGui::SetNextItemWidth(300.0f);
    if (ImGui::IsWindowAppearing()) {
        ImGui::SetKeyboardFocusHere();
    }
    const bool entered = ImGui::InputText("##uiname", uiName_, sizeof(uiName_), ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SetNextItemWidth(300.0f);
    ImGui::Combo("##uikind", &uiKind_, "Empty\0Main Menu (title, Start / Continue / Quit)\0HUD (health bar)\0");
    ImGui::TextDisabled("Writes ui/<name>.rml and ui/<name>.rcss and opens the .rml.");
    ImGui::Spacing();
    bool close = false;
    if (ImGui::Button("Create", ImVec2(100, 0)) || entered) {
        if (create_.newUiDocument && create_.newUiDocument(uiName_, static_cast<UiKind>(uiKind_), &uiError_)) {
            close = true;
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(100, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
        close = true;
    }
    if (!uiError_.empty()) {
        ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f), "%s", uiError_.c_str());
    }
    if (close) {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

// UI documents (ui/*.rml) are not assets (no GUID, no cook): their own row of tiles below the assets. Double click opens the file.
void AssetBrowser::drawUiTiles(const std::string &filter) {
    std::vector<std::string> names = create_.projectRoot.empty() ? std::vector<std::string>() : listUiDocuments(create_.projectRoot);
    names.erase(std::remove_if(names.begin(), names.end(),
                               [&](const std::string &name) {
                                   return !filter.empty() && name.find(filter) == std::string::npos;
                               }),
                names.end());
    uiListed_ = static_cast<int64_t>(names.size());
    if (names.empty() || (typeFilter_ >= 1 && typeFilter_ <= 3)) {
        return;
    }
    ImGui::Separator();
    ImGui::TextDisabled("UI documents (double click to edit)");
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float labelHeight = ImGui::GetTextLineHeight();
    const int columns = std::max(1, static_cast<int>((ImGui::GetContentRegionAvail().x + spacing) / (tileSize_ + spacing)));
    int index = 0;
    for (const std::string &name : names) {
        if (index % columns != 0) {
            ImGui::SameLine();
        }
        ImGui::PushID(name.c_str());
        ImGui::BeginGroup();
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton("ui_tile", ImVec2(tileSize_, tileSize_ + labelHeight + 2.0f));
        const bool hovered = ImGui::IsItemHovered();
        ImDrawList *list = ImGui::GetWindowDrawList();
        const ImVec2 corner(origin.x + tileSize_, origin.y + tileSize_);
        list->AddRectFilled(origin, corner, IM_COL32(70, 96, 66, 255), 4.0f);
        const ImVec2 size = ImGui::CalcTextSize("UI");
        list->AddText(ImVec2(origin.x + (tileSize_ - size.x) * 0.5f, origin.y + (tileSize_ - size.y) * 0.5f), IM_COL32(200, 205, 215, 255), "UI");
        if (hovered) {
            list->AddRect(origin, corner, IM_COL32(170, 175, 190, 255), 4.0f, 0, 2.0f);
        }
        list->PushClipRect(ImVec2(origin.x, corner.y + 2.0f), ImVec2(corner.x, corner.y + 2.0f + labelHeight), true);
        list->AddText(ImVec2(origin.x + 2.0f, corner.y + 2.0f), IM_COL32(220, 222, 228, 255), (name + ".rml").c_str());
        list->PopClipRect();
        if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && create_.openFile) {
            create_.openFile((create_.projectRoot / "ui" / (name + ".rml")).string());
        }
        if (hovered) {
            ImGui::SetItemTooltip("ui/%s.rml and .rcss", name.c_str());
        }
        ImGui::EndGroup();
        ImGui::PopID();
        ++index;
    }
}

// Prefabs (assets/*.prefab) are not assets either: tiles you drag into the viewport (payload "stok.prefab" = the source path).
void AssetBrowser::drawPrefabTiles(const std::string &filter) {
    std::vector<std::string> names;
    std::error_code ec;
    if (!create_.projectRoot.empty()) {
        for (const auto &entry : std::filesystem::directory_iterator(create_.projectRoot / "assets", ec)) {
            if (entry.is_regular_file(ec) && entry.path().extension() == ".prefab") {
                const std::string name = entry.path().stem().string();
                if (filter.empty() || name.find(filter) != std::string::npos) {
                    names.push_back(name);
                }
            }
        }
    }
    std::sort(names.begin(), names.end());
    if (names.empty() || (typeFilter_ >= 1 && typeFilter_ <= 3)) {
        return;
    }
    ImGui::Separator();
    ImGui::TextDisabled("Prefabs (drag into the viewport)");
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float labelHeight = ImGui::GetTextLineHeight();
    const int columns = std::max(1, static_cast<int>((ImGui::GetContentRegionAvail().x + spacing) / (tileSize_ + spacing)));
    int index = 0;
    for (const std::string &name : names) {
        if (index % columns != 0) {
            ImGui::SameLine();
        }
        ImGui::PushID(name.c_str());
        ImGui::BeginGroup();
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton("prefab_tile", ImVec2(tileSize_, tileSize_ + labelHeight + 2.0f));
        const bool hovered = ImGui::IsItemHovered();
        const std::string source = "project://assets/" + name + ".prefab";
        if (ImGui::BeginDragDropSource()) {
            ImGui::SetDragDropPayload(PREFAB_PAYLOAD, source.c_str(), source.size() + 1);
            ImGui::TextUnformatted(name.c_str());
            ImGui::EndDragDropSource();
        }
        ImDrawList *list = ImGui::GetWindowDrawList();
        const ImVec2 corner(origin.x + tileSize_, origin.y + tileSize_);
        list->AddRectFilled(origin, corner, IM_COL32(60, 86, 120, 255), 4.0f);
        const ImVec2 size = ImGui::CalcTextSize("Prefab");
        list->AddText(ImVec2(origin.x + (tileSize_ - size.x) * 0.5f, origin.y + (tileSize_ - size.y) * 0.5f), IM_COL32(200, 205, 215, 255), "Prefab");
        if (hovered) {
            list->AddRect(origin, corner, IM_COL32(170, 175, 190, 255), 4.0f, 0, 2.0f);
        }
        list->PushClipRect(ImVec2(origin.x, corner.y + 2.0f), ImVec2(corner.x, corner.y + 2.0f + labelHeight), true);
        list->AddText(ImVec2(origin.x + 2.0f, corner.y + 2.0f), IM_COL32(220, 222, 228, 255), name.c_str());
        list->PopClipRect();
        if (hovered) {
            ImGui::SetItemTooltip("%s", source.c_str());
        }
        ImGui::EndGroup();
        ImGui::PopID();
        ++index;
    }
}

void AssetBrowser::draw() {
    STOK_PROFILE_ZONE("asset browser panel");
    if (ImGui::SmallButton("Create")) {
        ImGui::OpenPopup("create_menu");
    }
    if (ImGui::BeginPopup("create_menu")) {
        drawCreateItems();
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Refresh")) {
        refresh();
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(160.0f);
    ImGui::InputTextWithHint("##filter", "filter by name", filterText_, sizeof(filterText_));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(110.0f);
    ImGui::Combo("##type", &typeFilter_, "All types\0Models\0Textures\0Materials\0UI documents\0");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(90.0f);
    ImGui::SliderFloat("##size", &tileSize_, 56.0f, 160.0f, "%.0f px");
    ImGui::Separator();
    if (!message_.empty()) {
        ImGui::TextDisabled("%s", message_.c_str());
    }
    if (cookError_) {
        ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.35f, 1.0f), "%s", cookText_.c_str());
    } else if (cookRunning_) {
        ImGui::TextDisabled("%s", cookProgress_.empty() ? "Cooking assets..." : cookProgress_.c_str());
        if (cookFraction_ >= 0.0) {
            ImGui::SameLine();
            ImGui::ProgressBar(static_cast<float>(cookFraction_), ImVec2(120.0f, 0.0f));
        }
        if (cancelCook_) {
            ImGui::SameLine();
            if (ImGui::SmallButton("Cancel")) {
                cancelCook_();
            }
        }
    } else if (pendingCook() != 0) {
        ImGui::TextDisabled("%s%zu asset(s) wait for the cook", cookText_.empty() ? "" : (cookText_ + ": ").c_str(), pendingCook());
        if (cookNow_) {
            ImGui::SameLine();
            if (ImGui::SmallButton("Cook now")) {
                cookNow_();
            }
        }
    } else if (!cookText_.empty()) {
        ImGui::TextDisabled("%s", cookText_.c_str());
    }

    const std::optional<AssetType> type = typeFilter_ == 1 ? std::optional(AssetType::Model)
                                          : typeFilter_ == 2 ? std::optional(AssetType::Texture)
                                          : typeFilter_ == 3 ? std::optional(AssetType::Material)
                                                             : std::nullopt;
    const std::vector<const AssetRecord *> shown =
        typeFilter_ == 4 ? std::vector<const AssetRecord *>() : filterAssets(database_.report().assets, filterText_, type);
    shown_ = static_cast<int64_t>(shown.size());
    thumbnailsShown_ = 0;
    if (shown.empty() && typeFilter_ != 4) {
        ImGui::TextDisabled(database_.size() == 0 ? "No assets in the project's assets folder." : "No asset matches the filter.");
    }

    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float labelHeight = ImGui::GetTextLineHeight();
    const int columns = std::max(1, static_cast<int>((ImGui::GetContentRegionAvail().x + spacing) / (tileSize_ + spacing)));
    std::unordered_set<Guid> visible;
    int index = 0;
    for (const AssetRecord *record : shown) {
        if (index % columns != 0) {
            ImGui::SameLine();
        }
        ImGui::PushID(index);
        ImGui::BeginGroup();
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const bool clicked = ImGui::InvisibleButton("tile", ImVec2(tileSize_, tileSize_ + labelHeight + 2.0f));
        const bool hovered = ImGui::IsItemHovered();
        ImDrawList *list = ImGui::GetWindowDrawList();
        const ImVec2 corner(origin.x + tileSize_, origin.y + tileSize_);
        list->AddRectFilled(origin, corner, tileColor(record->type), 4.0f);

        bool pictureDrawn = false;
        if (record->type == AssetType::Texture && ImGui::IsRectVisible(origin, corner)) {
            visible.insert(record->guid);
            auto found = thumbnails_.find(record->guid);
            if (found == thumbnails_.end() && thumbnails_.size() < MAX_THUMBNAILS) {
                found = thumbnails_.emplace(record->guid, assets_.loadTexture(record->guid)).first;
            }
            if (found != thumbnails_.end() && found->second.ready()) {
                if (const uint64_t id = renderer_.uiTextureId(found->second.gpu()); id != 0) {
                    list->AddImage(ImTextureRef(static_cast<ImTextureID>(id)), ImVec2(origin.x + 2.0f, origin.y + 2.0f), ImVec2(corner.x - 2.0f, corner.y - 2.0f));
                    pictureDrawn = true;
                    ++thumbnailsShown_;
                }
            }
        }
        const bool waitingForCook = uncooked_.contains(record->guid);
        if (waitingForCook && cookRunning_) {
            list->AddText(ImVec2(origin.x + 4.0f, origin.y + 4.0f), IM_COL32(255, 200, 90, 255), "cooking...");
        } else if (waitingForCook) {
            list->AddText(ImVec2(origin.x + 4.0f, origin.y + 4.0f), IM_COL32(255, 110, 90, 255), "not cooked");
        }
        if (!pictureDrawn) {
            const char *word = tileWord(record->type);
            const ImVec2 size = ImGui::CalcTextSize(word);
            list->AddText(ImVec2(origin.x + (tileSize_ - size.x) * 0.5f, origin.y + (tileSize_ - size.y) * 0.5f), IM_COL32(200, 205, 215, 255), word);
        }
        if (selected_ == record->guid || hovered) {
            list->AddRect(origin, corner, selected_ == record->guid ? IM_COL32(255, 190, 70, 255) : IM_COL32(170, 175, 190, 255), 4.0f, 0, 2.0f);
        }
        // the name, cut to the tile's width
        list->PushClipRect(ImVec2(origin.x, corner.y + 2.0f), ImVec2(corner.x, corner.y + 2.0f + labelHeight), true);
        list->AddText(ImVec2(origin.x + 2.0f, corner.y + 2.0f), IM_COL32(220, 222, 228, 255), assetFileName(record->path).c_str());
        list->PopClipRect();

        if (clicked) {
            selected_ = record->guid;
        }
        if (hovered && record->type == AssetType::Material && create_.openMaterial && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            create_.openMaterial(record->path);
        }
        if (ImGui::BeginDragDropSource()) {
            ImGui::SetDragDropPayload(PAYLOAD, &record->guid, sizeof(Guid));
            ImGui::TextUnformatted(assetFileName(record->path).c_str());
            ImGui::EndDragDropSource();
        }
        if (hovered && !ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
            ImGui::SetItemTooltip("%s\n%s (%s)", record->path.c_str(), record->guid.toString().c_str(), assetTypeName(record->type));
        }
        if (ImGui::BeginPopupContextItem("tile_menu")) {
            selected_ = record->guid;
            if (ImGui::MenuItem("Copy GUID")) {
                ImGui::SetClipboardText(record->guid.toString().c_str());
            }
            if (record->type == AssetType::Material && create_.openMaterial && ImGui::MenuItem("Edit Material")) {
                create_.openMaterial(record->path);
            }
            if (record->type == AssetType::Model && ImGui::MenuItem("Add to Scene")) {
                addToScene(*record);
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Rename...")) {
                target_ = *record;
                renameText_ = std::filesystem::path(assetFileName(record->path)).stem().string();
                targetError_.clear();
                wantRename_ = true;
            }
            if (ImGui::MenuItem("Delete...")) {
                target_ = *record;
                targetError_.clear();
                wantDelete_ = true;
            }
            ImGui::EndPopup();
        }
        ImGui::EndGroup();
        ImGui::PopID();
        ++index;
    }
    // tiles that scrolled out of sight give their textures back
    for (auto it = thumbnails_.begin(); it != thumbnails_.end();) {
        it = visible.contains(it->first) ? std::next(it) : thumbnails_.erase(it);
    }
    drawUiTiles(filterText_);
    drawPrefabTiles(filterText_);
    if (ImGui::BeginPopupContextWindow("create_empty", ImGuiPopupFlags_MouseButtonRight | ImGuiPopupFlags_NoOpenOverItems)) {
        ImGui::TextDisabled("Create");
        drawCreateItems();
        ImGui::EndPopup();
    }
    drawCreateDialog();
    drawFileDialogs();
}

bool AssetBrowser::deleteAsset(const AssetRecord &record, std::string *error) {
    STOK_PROFILE_ZONE("asset delete");
    const auto source = vfs_.resolveToDisk(record.path, false, nullptr);
    if (!source || record.path.rfind(ASSET_ROOT, 0) != 0) {
        if (error) {
            *error = "Only files of this project can be deleted.";
        }
        return false;
    }
    const auto trash = [&](const std::filesystem::path &file, std::string *err) {
        return trash_ ? trash_(file, err) : moveToRecycleBin(file, err);
    };
    if (!trash(*source, error)) {
        return false;
    }
    std::filesystem::path meta = *source;
    meta += ".meta";
    std::error_code ec;
    if (std::filesystem::exists(meta, ec)) {
        std::string ignored;
        trash(meta, &ignored);
    }
    // the cooked file is a cache: gone for good, it is rebuilt from the source
    if (const auto cooked = vfs_.resolveToDisk(cookedPath(record.guid), false, nullptr)) {
        std::filesystem::remove(*cooked, ec);
    }
    ++deleted_;
    STOK_LOG_INFO(Editor, "deleted asset {}", record.path);
    return true;
}

bool AssetBrowser::renameAsset(const AssetRecord &record, const std::string &newName, std::string *error) {
    STOK_PROFILE_ZONE("asset rename");
    const auto source = vfs_.resolveToDisk(record.path, false, nullptr);
    if (!source) {
        if (error) {
            *error = "The file has no place on disk.";
        }
        return false;
    }
    std::filesystem::path renamed;
    if (!renameAssetFiles(*source, newName, &renamed, error)) {
        return false;
    }
    ++renamed_;
    STOK_LOG_INFO(Editor, "renamed asset {} to {}", record.path, newName);
    return true;
}

void AssetBrowser::drawFileDialogs() {
    if (wantDelete_) {
        ImGui::OpenPopup("Delete Asset");
        wantDelete_ = false;
    }
    if (wantRename_) {
        ImGui::OpenPopup("Rename Asset");
        wantRename_ = false;
    }
    const ImVec2 center = ImGui::GetMainViewport()->GetCenter();
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("Delete Asset", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Delete \"%s\"?", assetFileName(target_.path).c_str());
        ImGui::TextDisabled("The file and its .meta go to the Recycle Bin. Scenes that use it show a missing asset.");
        ImGui::Spacing();
        bool close = false;
        if (ImGui::Button("Delete", ImVec2(100, 0))) {
            if (deleteAsset(target_, &targetError_)) {
                close = true;
                refresh();
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(100, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            close = true;
        }
        if (!targetError_.empty()) {
            ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f), "%s", targetError_.c_str());
        }
        if (close) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("Rename Asset", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("New name for \"%s\":", assetFileName(target_.path).c_str());
        ImGui::SetNextItemWidth(320.0f);
        if (ImGui::IsWindowAppearing()) {
            ImGui::SetKeyboardFocusHere();
        }
        char buffer[256];
        std::snprintf(buffer, sizeof(buffer), "%s", renameText_.c_str());
        const bool entered = ImGui::InputText("##assetrename", buffer, sizeof(buffer), ImGuiInputTextFlags_EnterReturnsTrue);
        renameText_ = buffer;
        ImGui::Spacing();
        const bool rename = ImGui::Button("Rename", ImVec2(100, 0)) || entered;
        ImGui::SameLine();
        bool close = false;
        if (ImGui::Button("Cancel", ImVec2(100, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            close = true;
        } else if (rename && renameAsset(target_, renameText_, &targetError_)) {
            close = true;
            refresh();
        }
        if (!targetError_.empty()) {
            ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f), "%s", targetError_.c_str());
        }
        if (close) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

void AssetBrowser::publishStats(FrameStats &stats) const {
    stats.setCounter("editor.assets.listed", static_cast<int64_t>(database_.size()));
    stats.setCounter("editor.assets.uncooked", static_cast<int64_t>(uncooked_.size()));
    stats.setCounter("editor.assets.shown", shown_);
    stats.setCounter("editor.assets.thumbnails", thumbnailsShown_);
    stats.setCounter("editor.assets.refreshes", refreshes_);
    stats.setCounter("editor.assets.added_to_scene", addedToScene_);
    stats.setCounter("editor.assets.deleted", deleted_);
    stats.setCounter("editor.assets.renamed", renamed_);
    stats.setCounter("editor.ui_documents", create_.projectRoot.empty() ? 0 : static_cast<int64_t>(listUiDocuments(create_.projectRoot).size()));
    stats.setCounter("editor.ui_documents_created", uiCreated_);
}

} // namespace stok::editor
