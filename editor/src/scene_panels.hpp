#pragma once

#include "primitives.hpp"
#include "scene_editing.hpp"

#include <glm/glm.hpp>

#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace stok::editor {

// The contents of the Hierarchy and Inspector panels (Task 6.3). Both are drawn inside the shell's
// ImGui windows, every frame, and change the scene only through SceneEditing. The inspector is
// generated from the reflection registry: one widget per field type, read-only fields disabled,
// hidden fields left out, ranges and steps from the field's attributes. State that must outlive a
// frame (a half-typed GUID, the Euler angles being dragged) lives here.
class ScenePanels {
public:
    explicit ScenePanels(SceneEditing &editing) : editing_(editing) {}

    void drawHierarchy();
    void drawInspector();
    // The Edit menu (Undo, Redo) and the Ctrl+Z / Ctrl+Y / Ctrl+Shift+Z shortcuts (Task 6.4); runs
    // inside the main menu bar.
    void drawEditMenu();

    // Task 13.4: Entity > Cube / Plane (and the "+ Entity" list); the handler writes the shape's
    // files, creates and selects the entity.
    void setPrimitiveHandler(std::function<void(PrimitiveKind)> handler) {
        addPrimitive_ = std::move(handler);
    }
    // Task 13.5: F2 / double click in the Hierarchy renames; Ctrl+D duplicates; Delete deletes (all
    // undoable).
    void beginRename(Entity entity);
    void copyToClipboard();
    void pasteFromClipboard();

    int64_t inspectorWidgets() const {
        return widgets_;
    } // widgets drawn so far (editor.inspector.widgets)

private:
    // One field of one component; true if the user changed it (and the edit was made, or
    // `lastError_` says why not).
    void drawAddEntityItems();
    void drawField(Entity entity, const ComponentInfo &component, const FieldInfo &field);

    SceneEditing &editing_;
    std::function<void(PrimitiveKind)> addPrimitive_;
    Entity renaming_ = entt::null;
    bool renameFocus_ = false;
    char renameText_[128] = "";
    char hierarchyFilter_[64] = "";
    Entity lastSelected_ = entt::null;
    std::unordered_set<uint32_t> pendingOpen_; // rows to expand next frame (ancestors of a new selection)
    std::string lastError_;
    std::unordered_map<uint32_t, std::string>
        textEdits_; // by widget id: text being typed that is not a value yet (GUIDs)
    std::unordered_map<uint32_t, glm::vec3>
        eulerEdits_; // by widget id: the Euler angles (degrees) of a rotation while it is dragged
    bool scaleLocked_ = false; // the lock next to Transform.scale (uniform scale)
    int64_t widgets_ = 0;
};

} // namespace stok::editor
