#pragma once

#include "stok/scene/reflection.hpp"
#include "stok/scene/world.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace stok {
class FrameStats;
}

namespace stok::editor {

struct HierarchyRow {
    Entity entity = entt::null;
    int depth = 0;
    std::string label;
};

// What the hierarchy and inspector panels do to the scene (Task 6.3). Every change the editor makes to a world goes through here, by names and
// values from the reflection registry, so one place can later record it for undo (Task 6.4) and tests drive it without a window or a GPU.
//
//   SceneEditing editing(world, types);
//   Entity cube = editing.createEntity("Cube");
//   editing.setField(cube, "Transform", "position", glm::vec3(0, 1, 0), &error);   // refused: read-only, out of range, wrong type ...
//   editing.select(cube);
//   for (const HierarchyRow &row : editing.rows()) ...                              // the tree, depth first
class SceneEditing {
  public:
    // `world` and `types` must outlive this object.
    SceneEditing(World &world, const TypeRegistry &types) : world_(world), types_(types) {}

    World &world() { return world_; }
    const World &world() const { return world_; }
    const TypeRegistry &types() const { return types_; }

    // The selected entity; entt::null when nothing is (a destroyed entity is deselected). Selecting a dead entity selects nothing.
    Entity selected() const { return world_.valid(selected_) ? selected_ : Entity{entt::null}; }
    void select(Entity entity);

    // The entity's Name, or "Entity <number>" without one.
    std::string label(Entity entity) const;
    // Every entity, roots in creation order, each followed by its subtree (first child first).
    std::vector<HierarchyRow> rows() const;

    // A new entity with a Name, an IdComponent and a Transform, below `parent` (entt::null: a root). Not selected.
    Entity createEntity(std::string name, Entity parent = entt::null);
    // Makes `child` a child of `parent` (entt::null: a root), keeping its local transform; refused for a cycle or a dead entity.
    bool reparent(Entity child, Entity parent, std::string *error);
    // The entity and its children; false for a dead entity.
    bool destroyEntity(Entity entity);

    // Sets one field of one component: the reflection registry checks type, range, enum index and read-only. False and a message when refused.
    bool setField(Entity entity, std::string_view component, std::string_view field, const FieldValue &value, std::string *error);
    // Adds a default-constructed component (replacing nothing: an entity that has it refuses). The "Id" component is not added or removed by hand.
    bool addComponent(Entity entity, std::string_view component, std::string *error);
    bool removeComponent(Entity entity, std::string_view component, std::string *error);

    // editor.edits (accepted setField), editor.edits.refused, editor.entities.created/.destroyed, editor.components.added/.removed, editor.entities.reparented
    void publishStats(FrameStats &stats) const;

  private:
    const ComponentInfo *componentFor(Entity entity, std::string_view component, std::string *error) const;

    World &world_;
    const TypeRegistry &types_;
    Entity selected_ = entt::null;
    int64_t edits_ = 0;
    int64_t refused_ = 0;
    int64_t created_ = 0;
    int64_t destroyed_ = 0;
    int64_t added_ = 0;
    int64_t removed_ = 0;
    int64_t reparented_ = 0;
};

} // namespace stok::editor
