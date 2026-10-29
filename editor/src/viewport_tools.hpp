#pragma once

#include "gizmo.hpp"
#include "scene_editing.hpp"
#include "stok/core/guid.hpp"

#include "stok/core/cvar.hpp"

#include <glm/glm.hpp>

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace stok {
class FrameStats;
}

namespace stok::editor {

// What happens in the Viewport panel besides the picture (Task 6.5): the Move / Rotate / Scale
// toolbar and the transform gizmo of the selected entity (drawn with ImGui over the picture,
// dragged through SceneEditing so a drag is one undo step), and the click that asks for a pick. A
// pick is answered by the renderer's entity id view: `main` renders the scene as ids, reads the
// pixel and selects the entity (the request is served at the start of the next frame, so the
// picture the user clicked on is the one that is read).
//
//   tools.setView(viewProjection, cameraPosition, targetSize);   // before the frame is built
//   shell.setPanelContent("Viewport", [&] { tools.draw(); });    // inside the panel's ImGui window
//   if (auto pixel = tools.takePickRequest()) ... select the entity under *pixel
class ViewportTools {
public:
    explicit ViewportTools(SceneEditing &editing) : editing_(editing) {}

    // The camera of this frame: world -> clip of the whole render target
    // (cameraViewProjectionInRect), where the camera is, and the target size.
    void setView(const glm::mat4 &viewProjection, const glm::vec3 &cameraPosition,
                 const glm::vec2 &targetSize);
    // Runs inside the Viewport panel's ImGui window, every frame.
    void draw();
    // The pixel of a click that was not on a gizmo and not a drag; empty if there was none since
    // the last call.
    std::optional<glm::ivec2> takePickRequest();
    // F over the viewport with an entity selected: where to look (its world position) and how far
    // back to stand (from its scale); empty if there was none.
    struct FocusRequest {
        glm::vec3 center;
        float distance;
    };
    std::optional<FocusRequest> takeFocusRequest();
    // The result of a pick: selects the entity (entt::null clears the selection).
    void pickResolved(Entity entity);

    // Task 13.7: a material tile dropped on the viewport assigns it to the entity under the cursor (a pick at the drop, then
    // assignMaterial). `isMaterial` tells whether an asset GUID is a material; without it nothing is accepted.
    void setMaterialCheck(std::function<bool(Guid)> isMaterial) { isMaterial_ = std::move(isMaterial); }
    // Sets MeshRenderer::material of the entity (one undo step, selects it). False + message when it has no MeshRenderer.
    bool assignMaterial(Entity entity, Guid material, std::string *error);

    // Task 6.7: the Play / Pause / Stop buttons. `state` returns 0 stopped, 1 playing, 2 paused.
    // Without it the buttons are not drawn.
    struct PlayControls {
        std::function<int()> state;
        std::function<void()> play, pause, stop;
    };
    void setPlayControls(PlayControls controls) { play_ = std::move(controls); }

    // Task 13.1 / 13.2: the scene list in the toolbar and the "Play in Player" button. Without
    // `sceneName` the scene list is not drawn.
    struct SceneControls {
        std::function<std::string()>
            sceneName; // "Untitled" or the project-relative file, with a * when changed
        std::function<std::vector<std::string>()> listScenes; // every .scene file of the project
        std::function<void(const std::string &)>
            openScene; // asks about unsaved changes, then opens
        std::function<bool()> playerRunning;
        std::function<void()> playInPlayer;
        std::function<void()> stopPlayer; // terminates the standalone player
        std::function<void(const std::string &)> renameScene, deleteScene; // right click in the scene list: ask, then do
    };
    void setSceneControls(SceneControls controls) { scenes_ = std::move(controls); }

    // The snapping tunables (editor.snap.*); the toolbar magnet and its popup read and write them. Without them the
    // magnet is not drawn.
    struct SnapCVars {
        stok::CVar<bool> enabled;
        stok::CVar<double> move, rotateDegrees, scale;
    };
    void setSnapCVars(SnapCVars cvars) {
        snapCVars_ = std::move(cvars);
        haveSnapCVars_ = true;
    }

    Gizmo &gizmo() { return gizmo_; }
    // True while a handle is dragged or the pointer is over one (the editor camera and the
    // click-to-select leave the pointer alone).
    bool busy() const { return gizmo_.dragging(); }

    // editor.gizmo.drags, editor.pick.requests, editor.pick.hits, editor.selection (registry index
    // + 1 of the selected entity, 0 = none)
    void publishStats(FrameStats &stats) const;

private:
    bool currentTarget(GizmoTarget *out) const;
    void apply(const GizmoTarget &moved);

    SceneEditing &editing_;
    PlayControls play_;
    SceneControls scenes_;
    SnapCVars snapCVars_;
    bool haveSnapCVars_ = false;
    Gizmo gizmo_;
    GizmoView view_;
    bool viewSet_ = false;
    int hoveredAxis_ = -1;
    enum class PickMode { Replace, Toggle, Add }; // Ctrl / Shift held at the click (Task 13.6)
    PickMode pickMode_ = PickMode::Replace;
    std::optional<glm::vec2> pendingClick_;
    std::optional<glm::ivec2> pickRequest_;
    std::function<bool(Guid)> isMaterial_;
    std::optional<Guid> dropMaterial_; // the pick in flight belongs to a drop
    int64_t materialDrops_ = 0, materialAssigned_ = 0;
    std::optional<FocusRequest> focusRequest_;
    int64_t drags_ = 0;
    int64_t pickRequests_ = 0;
    int64_t pickHits_ = 0;
};

} // namespace stok::editor
