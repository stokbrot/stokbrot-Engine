#pragma once

#include "stok/asset/asset_database.hpp"
#include "stok/asset/asset_manager.hpp"
#include "stok/asset/material_asset.hpp"
#include "stok/core/guid.hpp"

#include <filesystem>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace stok {
class FrameStats;
class Renderer;
class Vfs;
} // namespace stok

namespace stok::editor {

// The Material panel (Task 13.7, decision 134): edits one `.mat` source file (JSON, stok/asset/material_source.hpp) without a text editor.
// Every PBR parameter, colour pickers, a picker plus drag target for each of the five texture slots, alpha mode and double sided, and a
// preview sphere drawn with ImGui (an approximation of the lighting, the base colour texture mapped flat; not a render of the engine's shader).
// A finished edit (an item released, a button, a test action) writes the file; the background cook and the hot reload do the rest, so the
// scene shows the change. The panel has its own undo (Undo / Redo buttons, Ctrl+Z / Ctrl+Y while it is focused); assigning a material to an
// entity goes through SceneEditing::setField and is undone with the scene.
//
//   MaterialEditor editor(renderer, vfs, assets);
//   shell.setPanelContent("Material", [&] { editor.draw(database); });
class MaterialEditor {
  public:
    // All three must outlive the editor.
    MaterialEditor(Renderer &renderer, Vfs &vfs, AssetManager &assets);

    // Writes project://assets/materials/<name>.mat (a white default) and opens it. False + message when the name is not a plain file name,
    // the file exists or the write fails.
    bool create(const std::string &name, std::string *error);
    // Reads the .mat at this virtual path into the panel (the undo history starts empty). False + message when it cannot be parsed.
    bool open(const std::string &path, std::string *error);
    // Called by the editor when the Material panel should be shown after open()/create(); true once, then false.
    bool takeShowRequest();

    // The panel's content. `database` lists the textures for the pickers (may be null).
    void draw(const AssetDatabase *database);

    // What the panel edits, for the tests and --test-do: each is one undo step and writes the file at once.
    const std::string &path() const { return path_; }
    const MaterialData &data() const { return data_; }
    bool setBaseColor(float r, float g, float b, float a);
    bool setTexture(MaterialTexture slot, Guid texture);
    bool undo();
    bool redo();
    bool canUndo() const { return !undo_.empty(); }
    bool canRedo() const { return !redo_.empty(); }

    // editor.material.open (0/1), .creates, .edits, .saves, .undone, .redone, .save_errors
    void publishStats(FrameStats &stats) const;

    // project:// is a read-only mount: materials are written as plain files below the project folder.
    void setProjectRoot(std::filesystem::path root) { projectRoot_ = std::move(root); }

  private:
    bool writeSource(const std::string &path, const std::string &text, std::string *error);
    std::filesystem::path projectRoot_;
    // `next` replaces the material; `record` = a new undo step (false while a drag continues the step that started it)
    void apply(const MaterialData &next, bool record);
    bool save();
    void drawPreview(float size);

    Renderer &renderer_;
    Vfs &vfs_;
    AssetManager &assets_;
    std::string path_;
    MaterialData data_;
    MaterialData saved_;
    std::vector<MaterialData> undo_, redo_;
    bool dirty_ = false;     // changed on screen, not written yet (an item is still held)
    bool gestureOpen_ = false;
    bool showRequest_ = false;
    std::string message_;
    bool messageIsError_ = false;
    std::unordered_map<Guid, TextureRef> previewTextures_;
    int64_t creates_ = 0, edits_ = 0, saves_ = 0, undone_ = 0, redone_ = 0, saveErrors_ = 0;
};

} // namespace stok::editor
