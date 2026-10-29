#pragma once

#include "scene_editing.hpp"
#include "ui_documents.hpp"

#include "stok/asset/asset_database.hpp"
#include "stok/asset/asset_manager.hpp"
#include "stok/core/guid.hpp"

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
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
    static constexpr const char *PREFAB_PAYLOAD = "stok.prefab"; // the prefab source path (Task 13.5)
    static constexpr size_t MAX_THUMBNAILS = 64; // the renderer has 256 texture slots in all

    // All four must outlive the browser.
    AssetBrowser(Renderer &renderer, Vfs &vfs, AssetManager &assets, SceneEditing &editing);

    // Scans project://assets again.
    void refresh();
    void draw();
    // Editor round 1: the background cook (decision 099): shown above the grid; a tile whose cooked file is missing or stale says so
    void setCookStatus(bool running, std::string text, bool error);
    // the cooker's progress line ("Cooking X 12/43 textures") and 0..1 (-1 = unknown), shown with a Cancel button while it runs
    void setCookProgress(std::string text, double fraction);
    // what the Cancel button (while cooking) and the Cook now button (assets wait, nothing runs, e.g. after a cancel) do
    void setCookActions(std::function<void()> cancel, std::function<void()> cookNow);

    // Decision 120: what the Create button and the right click on empty space do. The editor sets them; an action that is empty is left out of the menu.
    struct CreateActions {
        std::function<void()> newScene;
        std::function<void()> newComponent;
        std::function<bool(const std::string &name, UiKind kind, std::string *error)> newUiDocument; // writes ui/<name>.rml + .rcss and opens it
        std::function<bool(const std::string &name, std::string *error)> newMaterial;                 // writes materials/<name>.mat and opens the Material panel (Task 13.7)
        std::function<void(const std::string &path)> openMaterial;                                    // opens a .mat in the Material panel
        std::function<void(const std::string &file)> openFile;                                       // opens a file in the code editor
        std::filesystem::path projectRoot;                                                           // where ui/*.rml are listed
    };
    void setCreateActions(CreateActions actions) {
        create_ = std::move(actions);
        if (create_.newUiDocument) { // counts every document made, from the dialog or from --test-do
            create_.newUiDocument = [this, inner = std::move(create_.newUiDocument)](const std::string &name, UiKind kind, std::string *error) {
                const bool made = inner(name, kind, error);
                uiCreated_ += made ? 1 : 0;
                return made;
            };
        }
    }

    // Assets (and files without a .meta) that wait for the cook, as of the last refresh
    size_t pendingCook() const { return uncooked_.size() + missingMetas_; }
    size_t listed() const { return database_.size(); }
    const AssetDatabase &database() const { return database_; }

    // editor.assets.listed, .uncooked, .shown (after the filters), .thumbnails (textures shown as pictures this frame), .refreshes, .added_to_scene
    void publishStats(FrameStats &stats) const;

  private:
    void addToScene(const AssetRecord &record);
    void drawCreateItems();
    void drawUiTiles(const std::string &filter);
    void drawPrefabTiles(const std::string &filter);
    void drawCreateDialog();
    // U5: the confirm windows of the tile menu (Delete... goes to the Recycle Bin, with its .meta and cooked file)
    void drawFileDialogs();
    bool deleteAsset(const AssetRecord &record, std::string *error);
    bool renameAsset(const AssetRecord &record, const std::string &newName, std::string *error);
    std::function<bool(const std::filesystem::path &, std::string *)> trash_; // tests; empty = Recycle Bin

    bool wantDelete_ = false, wantRename_ = false;
    AssetRecord target_;
    std::string renameText_, targetError_;
    int64_t deleted_ = 0, renamed_ = 0;
    CreateActions create_;
    bool wantUiDialog_ = false;
    bool wantMaterialDialog_ = false;
    char materialName_[48] = "";
    std::string materialError_;
    char uiName_[48] = "";
    int uiKind_ = 0; // UiKind
    std::string uiError_;
    int64_t uiCreated_ = 0, uiListed_ = 0;

    Renderer &renderer_;
    Vfs &vfs_;
    AssetManager &assets_;
    SceneEditing &editing_;
    AssetDatabase database_;
    std::unordered_map<Guid, TextureRef> thumbnails_; // the textures of the tiles that are visible
    char filterText_[64] = "";
    int typeFilter_ = 0; // 0 all, 1 models, 2 textures, 3 materials, 4 UI documents
    float tileSize_ = 96.0f;
    Guid selected_;
    std::string message_;
    std::unordered_set<Guid> uncooked_; // assets whose cooked file is missing or stale (as of the last refresh)
    size_t missingMetas_ = 0;
    bool cookRunning_ = false;
    std::string cookProgress_;
    double cookFraction_ = -1.0;
    std::function<void()> cancelCook_, cookNow_;
    std::string cookText_;
    bool cookError_ = false;
    int64_t refreshes_ = 0;
    int64_t shown_ = 0;
    int64_t thumbnailsShown_ = 0;
    int64_t addedToScene_ = 0;
};

} // namespace stok::editor
