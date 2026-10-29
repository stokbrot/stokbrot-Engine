#pragma once

#include "asset_browser.hpp"
#include "game_overlay.hpp"
#include "material_editor.hpp"
#include "scene_editing.hpp"
#include "scene_panels.hpp"
#include "stok/asset/asset_manager.hpp"
#include "stok/core/frame_clock.hpp"
#include "stok/game/game_module.hpp"
#include "stok/game/gameplay.hpp"
#include "stok/platform/input_actions.hpp"
#include "stok/render/camera.hpp"
#include "stok/runtime/audio_runtime.hpp"
#include "stok/runtime/gameplay_glue.hpp"
#include "stok/runtime/nav_runtime.hpp"
#include "stok/runtime/physics_runtime.hpp"
#include "stok/runtime/player_runtime.hpp"
#include "stok/runtime/scene_runtime.hpp"
#include "stok/scene/reflection.hpp"
#include "stok/scene/world.hpp"
#include "viewport_tools.hpp"

#include <filesystem>
#include <memory>
#include <optional>
#include <string>

namespace stok {
class FrameStats;
class Renderer;
class Vfs;
class InputState;
} // namespace stok

namespace stok::editor {

// The scene the viewport shows (Task 6.2): a world with the project's start scene, the asset
// manager that loads its models and the runtime that turns the entities into a render list. One
// object per open project; closing the project destroys it. It lives and dies inside the renderer's
// life (the asset manager frees GPU meshes). The player does the same wiring; the editor does not
// move any entity yet (Task 6.3 on).
//
//   EditorScene scene(*renderer, vfs);
//   scene.load(project->rootDirectory() / project->startScene(), &error);
//   scene.update(dt);                      // every frame
//   view.list = scene.renderList();        // then the editor swaps in its own camera
class EditorScene {
public:
    // `renderer` and `vfs` must outlive the scene.
    EditorScene(Renderer &renderer, Vfs &vfs);

    // Task 8.2: registers a game module's components (so scene files with them load) and systems
    // (they run during Play). Call before load(). False and a message if the registry or the
    // schedule refused something. The module must outlive the scene.
    bool useGameModule(GameModule &module, std::string *error);

    // Loads a .scene file into the (empty) world and the models it names; false and a message if
    // the file cannot be read (the world stays empty).
    bool load(const std::filesystem::path &sceneFile, std::string *error);
    // Task 13.2: File > New Scene: an empty world, no history, not dirty. Refused (false) while
    // Play runs.
    bool newScene(std::string *error);
    // Task 13.2: File > Open Scene: replaces the world by the file; on a file that cannot be read
    // the old scene stays. Refused while Play runs.
    bool openScene(const std::filesystem::path &sceneFile, std::string *error);

    // Uploads what the asset manager finished loading, refreshes the transforms and extracts the
    // render list. `aspect` is the viewport's. While Playing, `input` (null = no input) drives the
    // game's actions: the player, the facade's actionPressed, the camera rig (decision 108).
    void update(double deltaSeconds, float aspect, InputState *input = nullptr);
    // Task 13.1: false in headless runs: Play then renders its audio offline instead of opening the
    // sound device.
    void setAudioDevice(bool open) { audioDevice_ = open; }
    // While Play runs: where the game's active camera looks from (the rig or the scene's camera);
    // empty when stopped or without a camera.
    const std::optional<Camera> &playCamera() const { return playCamera_; }
    // The game's UI (prompt, popups) as the Viewport draws it (decision 108)
    GameOverlay &overlay() { return overlay_; }
    // The facade, for tests and the stats
    game::Gameplay &gameplay() { return gameplay_; }

    const RenderList &renderList() const { return runtime_.renderList(); }
    // Where the first active camera entity of the scene looks from, if the scene has one (valid
    // after load).
    const std::optional<Camera> &sceneCamera() const { return sceneCamera_; }
    int64_t entityCount() const;

    // Task 6.3: what the panels do to the world (selection, field edits, entities) and the panels'
    // contents
    SceneEditing &editing() { return editing_; }
    ScenePanels &panels() { return panels_; }
    // Task 6.5: the gizmo, the toolbar and the click that asks for a pick
    ViewportTools &tools() { return tools_; }
    World &world() { return world_; }
    TypeRegistry &types() { return types_; } // U7: the game module registers into it
    // Task 6.6: the Assets panel
    AssetBrowser &assetBrowser() { return browser_; }
    // Task 13.7: the Material panel
    MaterialEditor &materialEditor() { return materials_; }
    // Editor round 1: an asset was cooked (again) in the background: reads its cooked file again;
    // handles see the new version after a later update()
    void reloadAsset(Guid guid) { assets_.reload(guid); }

    // Editor round 1: File > Save Scene: writes the world to `sceneFile` (atomically). Refused while
    // Play runs (the world is the simulation then).
    bool save(const std::filesystem::path &sceneFile, std::string *error);
    // Editor round 1: true when an edit, undo or redo happened since the scene was loaded or last saved
    // (the title and the status bar show it). Edits of Play do not count.
    bool dirty() const { return editing_.revision() != savedRevision_; }

    // Task 6.7: Play-in-editor. Play stores the scene text and runs the simulation in the editor's
    // world (fixed ticks of sim.tick_rate, as the player does); Pause holds it; Stop restores the
    // stored text, so the scene serializes exactly as before Play. Edits made while playing are not
    // recorded for undo and are thrown away by Stop.
    enum class PlayState { Stopped, Playing, Paused };
    PlayState playState() const { return playState_; }
    bool play();  // Stopped: starts; Paused: resumes. False if the scene text cannot be stored.
    void pause(); // Playing -> Paused
    void stop();  // Playing or Paused -> Stopped, scene restored
    // Seconds of simulated time since Play (0 when stopped).
    double playSeconds() const { return playSeconds_; }

    // scene.* of the world, asset.* of the manager and runtime.* of the extraction;
    // editor.play.state (0 stopped, 1 playing, 2 paused), .starts, .stops, .ticks, .stop_identical
    void publishStats(FrameStats &stats) const;

private:
    // order matters: the runtime and the assets are destroyed first (they hold model references and
    // GPU meshes)
    World world_;
    TypeRegistry types_;
    SceneEditing editing_{world_, types_};
    ScenePanels panels_{editing_};
    ViewportTools tools_{editing_};
    AssetManager assets_;
    AssetBrowser browser_; // holds texture references of the asset manager: destroyed before it
    MaterialEditor materials_; // so does the material preview
    SceneRuntime runtime_;
    std::optional<Camera> sceneCamera_;
    PlayState playState_ = PlayState::Stopped;
    std::string playSnapshot_; // the scene text from the moment of Play
    Guid playSelection_;
    FrameClock clock_;
    double playSeconds_ = 0.0;
    int64_t savedRevision_ = 0; // editing_.revision() at the last load or save
    int64_t saves_ = 0;
    int64_t newScenes_ = 0;
    int64_t opens_ = 0;
    int64_t playStarts_ = 0;
    int64_t playStops_ = 0;
    int64_t playTicks_ = 0;
    // Task 13.1: what Play adds (decision 108). Declared last: destroyed first, before the world
    // they hold pointers into.
    void ensureGameServices();
    Vfs &vfs_;
    bool audioDevice_ = false;
    std::optional<ActionMap> actionMap_;
    std::optional<ActionState> actionState_;
    PhysicsRuntime physics_;
    NavRuntime nav_;
    PlayerRuntime player_;
    game::Gameplay gameplay_;
    EventBus::Subscription triggers_;
    std::unique_ptr<AudioRuntime> audio_;
    bool gameServices_ = false;
    GameOverlay overlay_;
    std::optional<Camera> playCamera_;
    int64_t stopIdentical_ = -1; // after the last Stop: 1 if the scene text equals the one from
                                 // Play, 0 if not, -1 before any Stop
};

} // namespace stok::editor
