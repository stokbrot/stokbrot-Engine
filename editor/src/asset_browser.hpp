#pragma once

#include "scene_editing.hpp"

#include "stok/asset/asset_database.hpp"
#include "stok/asset/asset_manager.hpp"
#include "stok/core/guid.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace stok {
class FrameStats;
class Renderer;
class Vfs;
} // namespace stok

namespace stok::editor {

// The Assets panel (Task 6.6): every asset below project://assets as a grid of tiles, with a text filter, a type filter and a size slider.
// A texture's tile shows the texture itself (loaded through the AssetManager from the cooked file, only while the tile is visible, at most
// MAX_THUMBNAILS at a time); models and materials get a coloured tile with the type's name. Dragging a tile onto a GUID field of the inspector
// assigns the asset (payload "stok.asset", a Guid). The context menu copies the GUID and adds a model to the scene as a new entity with a
// MeshRenderer. The list is scanned when the panel is made and with the Refresh button; nothing is written to the project.
//
//   AssetBrowser browser(renderer, vfs, assets, editing);
//   shell.setPanelContent("Assets", [&] { browser.draw(); });
class AssetBrowser {
  public:
    static constexpr const char *PAYLOAD = "stok.asset";
    static constexpr size_t MAX_THUMBNAILS = 64; // the renderer has 256 texture slots in all

    // All four must outlive the browser.
    AssetBrowser(Renderer &renderer, Vfs &vfs, AssetManager &assets, SceneEditing &editing);

    // Scans project://assets again.
    void refresh();
    void draw();

    size_t listed() const { return database_.size(); }
    const AssetDatabase &database() const { return database_; }

    // editor.assets.listed, .shown (after the filters), .thumbnails (textures shown as pictures this frame), .refreshes, .added_to_scene
    void publishStats(FrameStats &stats) const;

  private:
    void addToScene(const AssetRecord &record);

    Renderer &renderer_;
    Vfs &vfs_;
    AssetManager &assets_;
    SceneEditing &editing_;
    AssetDatabase database_;
    std::unordered_map<Guid, TextureRef> thumbnails_; // the textures of the tiles that are visible
    char filterText_[64] = "";
    int typeFilter_ = 0; // 0 all, 1 models, 2 textures, 3 materials
    float tileSize_ = 96.0f;
    Guid selected_;
    std::string message_;
    int64_t refreshes_ = 0;
    int64_t shown_ = 0;
    int64_t thumbnailsShown_ = 0;
    int64_t addedToScene_ = 0;
};

} // namespace stok::editor
