#pragma once

#include "asset_browser.hpp"
#include "scene_editing.hpp"
#include "scene_panels.hpp"
#include "viewport_tools.hpp"

#include "stok/asset/asset_manager.hpp"
#include "stok/render/camera.hpp"
#include "stok/runtime/scene_runtime.hpp"
#include "stok/scene/reflection.hpp"
#include "stok/scene/world.hpp"

#include <filesystem>
#include <optional>
#include <string>

namespace stok {
class FrameStats;
class Renderer;
class Vfs;
} // namespace stok

namespace stok::editor {

// The scene the viewport shows (Task 6.2): a world with the project's start scene, the asset manager that loads its models and the runtime that
// turns the entities into a render list. One object per open project; closing the project destroys it. It lives and dies inside the renderer's
// life (the asset manager frees GPU meshes). The player does the same wiring; the editor does not move any entity yet (Task 6.3 on).
//
//   EditorScene scene(*renderer, vfs);
//   scene.load(project->rootDirectory() / project->startScene(), &error);
//   scene.update(dt);                      // every frame
//   view.list = scene.renderList();        // then the editor swaps in its own camera
class EditorScene {
  public:
    // `renderer` and `vfs` must outlive the scene.
    EditorScene(Renderer &renderer, Vfs &vfs);

    // Loads a .scene file into the (empty) world and the models it names; false and a message if the file cannot be read (the world stays empty).
    bool load(const std::filesystem::path &sceneFile, std::string *error);

    // Uploads what the asset manager finished loading, refreshes the transforms and extracts the render list. `aspect` is the viewport's.
    void update(double deltaSeconds, float aspect);

    const RenderList &renderList() const { return runtime_.renderList(); }
    // Where the first active camera entity of the scene looks from, if the scene has one (valid after load).
    const std::optional<Camera> &sceneCamera() const { return sceneCamera_; }
    int64_t entityCount() const;

    // Task 6.3: what the panels do to the world (selection, field edits, entities) and the panels' contents
    SceneEditing &editing() { return editing_; }
    ScenePanels &panels() { return panels_; }
    // Task 6.5: the gizmo, the toolbar and the click that asks for a pick
    ViewportTools &tools() { return tools_; }
    World &world() { return world_; }
    // Task 6.6: the Assets panel
    AssetBrowser &assetBrowser() { return browser_; }

    // scene.* of the world, asset.* of the manager and runtime.* of the extraction
    void publishStats(FrameStats &stats) const;

  private:
    // order matters: the runtime and the assets are destroyed first (they hold model references and GPU meshes)
    World world_;
    TypeRegistry types_;
    SceneEditing editing_{world_, types_};
    ScenePanels panels_{editing_};
    ViewportTools tools_{editing_};
    AssetManager assets_;
    AssetBrowser browser_; // holds texture references of the asset manager: destroyed before it
    SceneRuntime runtime_;
    std::optional<Camera> sceneCamera_;
};

} // namespace stok::editor
