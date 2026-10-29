#pragma once

#include "stok/core/guid.hpp"
#include "stok/scene/reflection.hpp"
#include "stok/scene/world.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace stok {
class FrameStats;
}

namespace stok::editor {

// The premade entities of the + Entity menu (decision 120).
enum class EntityPreset { Empty, Camera, DirectionalLight, PointLight, SpotLight, Player };

const char *presetName(EntityPreset preset);

struct HierarchyRow {
    Entity entity = entt::null;
    int depth = 0;
    std::string label;
};

// What the hierarchy and inspector panels do to the scene (Task 6.3). Every change the editor makes
// to a world goes through here, by names and values from the reflection registry, so one place can
// later record it for undo (Task 6.4) and tests drive it without a window or a GPU.
//
//   SceneEditing editing(world, types);
//   Entity cube = editing.createEntity("Cube");
//   editing.setField(cube, "Transform", "position", glm::vec3(0, 1, 0), &error);   // refused:
//   read-only, out of range, wrong type ... editing.select(cube); for (const HierarchyRow &row :
//   editing.rows()) ...                              // the tree, depth first
class SceneEditing {
public:
    // `world` and `types` must outlive this object.
    SceneEditing(World &world, const TypeRegistry &types) : world_(world), types_(types) {}

    World &world() { return world_; }
    const World &world() const { return world_; }
    const TypeRegistry &types() const { return types_; }

    // The selected entity; entt::null when nothing is (a destroyed entity is deselected). Selecting
    // a dead entity selects nothing.
    // Task 13.6: with several selected this is the primary one (the last added).
    Entity selected() const;
    void select(Entity entity);
    // Every selected entity, in the order they were added.
    std::vector<Entity> selection() const;
    bool isSelected(Entity entity) const;
    // Ctrl-click: adds the entity (it becomes the primary one) or removes it when it is selected already.
    void toggleSelect(Entity entity);
    void addToSelection(Entity entity);
    void setSelection(const std::vector<Entity> &entities);

    // One field edit applied to every selected entity that has the component. The edits of one gesture
    // (until endGesture) are ONE undo step.
    void setFieldOnSelection(std::string_view component, std::string_view field, const FieldValue &value,
                             std::string *error);
    // Several setField calls that belong together (a gizmo drag over many entities): begin, the edits, end.
    void beginEditGroup();
    void endEditGroup() { activeGroup_ = 0; }
    // Delete and Duplicate on every selected entity (a child whose parent is selected goes with the
    // parent), each ONE undo step. destroySelection returns how many were selected; duplicateSelection
    // selects the copies and returns them.
    size_t destroySelection();
    std::vector<Entity> duplicateSelection();
    // Ctrl+C / Ctrl+V: the selected subtrees as "stokbrot-clipboard" JSON text (one prefab per selected
    // root; empty when nothing is selected), and back. Pasting makes new entities (new Ids) as roots,
    // selects them and is ONE undo step; other text is refused with a message.
    std::string copySelection();
    std::vector<Entity> paste(std::string_view text, std::string *error);

    // The entity's Name, or "Entity <number>" without one.
    std::string label(Entity entity) const;
    // Every entity, roots in creation order, each followed by its subtree (first child first).
    std::vector<HierarchyRow> rows() const;

    // A new entity with a Name, an IdComponent and a Transform, below `parent` (entt::null: a
    // root). Not selected.
    Entity createEntity(std::string name, Entity parent = entt::null);
    // Task 13.4: createEntity plus a MeshRenderer showing `model`, as ONE undo step.
    // With `solid` the entity also gets a static box/sphere Collider that fits the primitive
    // (`sphere`: radius 0.5, else half extents 0.5; a plane is thin) so a player can stand on it.
    Entity createPrimitive(std::string name, const Guid &model, Entity parent = entt::null,
                           bool solid = false, bool sphere = false, bool plane = false);
    // A premade entity as ONE undo step; the first entity it makes is returned (the Player: the
    // capsule "Player", plus a root "Player Camera"; other active cameras are switched off so the
    // player's view renders).
    Entity createPreset(EntityPreset preset, Entity parent = entt::null);
    // Task 13.5: a copy of the entity and its subtree (new Ids, name + " (copy)", same parent) as
    // one undo step; entt::null when refused.
    Entity duplicate(Entity entity);
    // Task 13.5 (decision 128): prefabs. `project://` in a prefab source is this folder; set it before any of the calls below.
    void setProjectRoot(std::filesystem::path root) { projectRoot_ = std::move(root); }
    // Writes the entity and its subtree to project://assets/<name>.prefab (refused when the file exists) and makes the entity an instance
    // of it (a PrefabInstance on its root). The file write is not undone by undo, the change of the scene is.
    bool createPrefab(Entity entity, std::string_view name, std::string *error);
    // A new instance of the prefab `source` (e.g. "project://assets/crate.prefab") at `position` below `parent`, selected; ONE undo step.
    Entity placePrefab(std::string_view source, const glm::vec3 &position, Entity parent, std::string *error);
    // Writes the instance (the root of one) into its prefab file and updates every other instance of that file in the scene, keeping their
    // overrides (fields that differ from the old prefab, see mergePrefabOverrides); ONE undo step for the scene.
    bool applyPrefab(Entity instance, std::string *error);
    // The entity stops being an instance (its children stay); ONE undo step.
    bool unpackPrefab(Entity instance, std::string *error);
    // The prefab file of an instance root, empty for any other entity.
    std::string prefabSource(Entity entity) const;
    // How many fields of this instance differ from its prefab file (0 for a plain entity).
    int prefabOverrides(Entity instance) const;

    // Makes `child` a child of `parent` (entt::null: a root), keeping its local transform; refused
    // for a cycle or a dead entity.
    bool reparent(Entity child, Entity parent, std::string *error);
    // The entity and its children; false for a dead entity.
    bool destroyEntity(Entity entity);

    // Sets one field of one component: the reflection registry checks type, range, enum index and
    // read-only. False and a message when refused.
    bool setField(Entity entity, std::string_view component, std::string_view field,
                  const FieldValue &value, std::string *error);
    // Adds a default-constructed component (replacing nothing: an entity that has it refuses). The
    // "Id" component is not added or removed by hand.
    bool addComponent(Entity entity, std::string_view component, std::string *error);
    bool removeComponent(Entity entity, std::string_view component, std::string *error);

    // Task 6.4: undo and redo. Every accepted change above is one history entry; the field edits of
    // one drag are merged into one (see endGesture). A field edit is stored as old and new value,
    // anything that changes the structure (entities, components, hierarchy) as the scene text
    // before and after, so undoing it gives back the same bytes saveSceneToString wrote before.
    // Entities come back with their GUIDs, not their handles.
    bool canUndo() const { return recording_ && cursor_ > 0; }
    bool canRedo() const { return recording_ && cursor_ < history_.size(); }
    // Task 6.7: while the game plays, edits are not recorded and undo/redo do nothing (the history
    // from before Play stays and is valid again after Stop).
    bool recording() const { return recording_; }
    void setRecording(bool on) { recording_ = on; }
    // The id of the selected entity (null when nothing is selected or it has no IdComponent).
    Guid selectedId() const;
    // Replaces the whole world by the scene text and selects the entity with this id again (what
    // undo does for a structural entry).
    void restore(const std::string &text, const Guid &selected);
    bool undo();
    bool redo();
    // The next edit of the same field starts a new entry (call when the mouse is released after a
    // drag).
    void endGesture();
    // Forgets the history (a new scene was loaded).
    void clearHistory();
    // Task 13.2: destroys every entity, deselects and forgets the history (File > New Scene, before
    // another file is loaded). Not undoable.
    void clearAll();
    size_t historySize() const { return history_.size(); }
    // Counts every recorded change, undo and redo (never goes down, not even by undo): "the scene
    // may differ from the file" is revision() != the value at the last save.
    int64_t revision() const { return revision_; }
    // The entity with this IdComponent, or entt::null.
    Entity findById(const Guid &id) const;

    // editor.edits (accepted setField), editor.edits.refused, editor.entities.created/.destroyed,
    // editor.components.added/.removed, editor.entities.reparented, editor.undo.steps (entries),
    // editor.undo.undone, editor.undo.redone, editor.selection.count, editor.clipboard.copies/.pastes, editor.prefab.created/.placed/.applied/.instances_updated/.unpacked
    void publishStats(FrameStats &stats) const;

private:
    // One history entry. A field edit has `entity` set; otherwise it is a structural one with the
    // whole scene text before and after.
    struct Command {
        Guid entity;
        std::string component, field;
        FieldValue before, after;
        std::string textBefore, textAfter;
        Guid selectedBefore, selectedAfter;
        int64_t group = 0; // field edits of one multi-entity gesture share it and are undone together
        bool open = false; // can still absorb the next edit of the same field
    };

    const ComponentInfo *componentFor(Entity entity, std::string_view component,
                                      std::string *error) const;
    void push(Command command);
    // Runs `change` and records it as a structural entry when it succeeded and altered the scene
    // text.
    template <typename F>
    bool recorded(F &&change);
    Entity createEntityNow(std::string name, Entity parent);
    Entity duplicateNow(Entity entity);
    std::filesystem::path prefabPath(std::string_view source) const;
    bool addPrefabInstanceNow(Entity entity, std::string_view source);
    std::vector<Entity> selectedRoots() const; // selected entities without a selected ancestor
    void undoOne();
    void redoOne();
    bool destroyEntityNow(Entity entity);
    bool reparentNow(Entity child, Entity parent, std::string *error);
    bool addComponentNow(Entity entity, std::string_view component, std::string *error);
    bool removeComponentNow(Entity entity, std::string_view component, std::string *error);

    World &world_;
    const TypeRegistry &types_;
    std::vector<Entity> selection_;
    int64_t activeGroup_ = 0;  // set between beginEditGroup and endEditGroup
    int64_t gestureGroup_ = 0; // the group of the current gesture, 0 until the first grouped edit
    int64_t groupCounter_ = 0;
    std::filesystem::path projectRoot_;
    int64_t prefabsCreated_ = 0, prefabsPlaced_ = 0, prefabsApplied_ = 0, prefabInstancesUpdated_ = 0, prefabsUnpacked_ = 0;
    int64_t copied_ = 0;
    int64_t pasted_ = 0;
    std::vector<Command> history_;
    bool recording_ = true;
    size_t cursor_ = 0; // entries before it are applied; the ones after are the redo stack
    int64_t undone_ = 0;
    int64_t redone_ = 0;
    int64_t revision_ = 0;
    int64_t edits_ = 0;
    int64_t refused_ = 0;
    int64_t created_ = 0;
    int64_t destroyed_ = 0;
    int64_t added_ = 0;
    int64_t removed_ = 0;
    int64_t reparented_ = 0;
};

} // namespace stok::editor
