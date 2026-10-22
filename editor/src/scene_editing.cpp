#include "scene_editing.hpp"

#include "stok/core/frame_stats.hpp"
#include "stok/core/guid.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/scene/components.hpp"
#include "stok/scene/transform.hpp"

#include <algorithm>

STOK_DECLARE_LOG_CATEGORY(Editor)

namespace stok::editor {

namespace {

void fail(std::string *error, std::string text) {
    if (error) {
        *error = std::move(text);
    }
}

} // namespace

void SceneEditing::select(Entity entity) { selected_ = world_.valid(entity) ? entity : Entity{entt::null}; }

std::string SceneEditing::label(Entity entity) const {
    if (const Name *name = world_.registry().try_get<Name>(entity); name && !name->value.empty()) {
        return name->value;
    }
    return "Entity " + std::to_string(static_cast<uint32_t>(entt::to_integral(entity)));
}

std::vector<HierarchyRow> SceneEditing::rows() const {
    STOK_PROFILE_ZONE("hierarchy rows");
    std::vector<HierarchyRow> out;
    // an explicit stack, so a deep tree cannot overflow the call stack
    struct Item {
        Entity entity;
        int depth;
    };
    std::vector<Item> stack;
    std::vector<Entity> roots;
    for (const Entity entity : world_.registry().view<entt::entity>()) {
        if (parentOf(world_, entity) == entt::null) {
            roots.push_back(entity);
        }
    }
    std::sort(roots.begin(), roots.end(), [](Entity x, Entity y) { return entt::to_integral(x) < entt::to_integral(y); }); // creation order (the registry view runs backwards)
    for (auto root = roots.rbegin(); root != roots.rend(); ++root) {
        stack.push_back({*root, 0});
    }
    while (!stack.empty()) {
        const Item item = stack.back();
        stack.pop_back();
        out.push_back({item.entity, item.depth, label(item.entity)});
        const std::vector<Entity> children = childrenOf(world_, item.entity);
        for (auto child = children.rbegin(); child != children.rend(); ++child) {
            stack.push_back({*child, item.depth + 1});
        }
    }
    return out;
}

Entity SceneEditing::createEntity(std::string name, Entity parent) {
    const Entity entity = world_.create();
    entt::registry &reg = world_.registry();
    reg.emplace<IdComponent>(entity, IdComponent{Guid::generate()});
    reg.emplace<Name>(entity, Name{std::move(name)});
    reg.emplace<Transform>(entity);
    if (parent != entt::null && world_.valid(parent)) {
        setParent(world_, entity, parent);
    }
    ++created_;
    return entity;
}

bool SceneEditing::reparent(Entity child, Entity parent, std::string *error) {
    if (!world_.valid(child) || (parent != entt::null && !world_.valid(parent))) {
        fail(error, "the entity does not exist");
        return false;
    }
    if (parentOf(world_, child) == parent) {
        return true; // already there
    }
    if (parent != entt::null && (parent == child || isDescendantOf(world_, parent, child))) { // checked here: setParent would log an error for it
        fail(error, "an entity cannot become a child of itself or of one of its own children");
        return false;
    }
    if (!setParent(world_, child, parent)) {
        fail(error, "an entity cannot become a child of itself or of one of its own children");
        return false;
    }
    ++reparented_;
    return true;
}

bool SceneEditing::destroyEntity(Entity entity) {
    if (!world_.valid(entity)) {
        return false;
    }
    world_.destroy(entity); // the children go with it
    ++destroyed_;
    return true;
}

const ComponentInfo *SceneEditing::componentFor(Entity entity, std::string_view component, std::string *error) const {
    if (!world_.valid(entity)) {
        fail(error, "the entity does not exist");
        return nullptr;
    }
    const ComponentInfo *info = types_.find(component);
    if (!info) {
        fail(error, "unknown component '" + std::string(component) + "'");
    }
    return info;
}

bool SceneEditing::setField(Entity entity, std::string_view component, std::string_view field, const FieldValue &value, std::string *error) {
    STOK_PROFILE_ZONE("inspector set field");
    if (types_.setField(world_.registry(), entity, component, field, value, error)) {
        ++edits_;
        return true;
    }
    ++refused_;
    return false;
}

bool SceneEditing::addComponent(Entity entity, std::string_view component, std::string *error) {
    const ComponentInfo *info = componentFor(entity, component, error);
    if (!info) {
        return false;
    }
    if (info->name == "Id") {
        fail(error, "the Id of an entity is made when it is created");
        return false;
    }
    if (info->has(world_.registry(), entity)) {
        fail(error, "the entity has '" + info->name + "' already");
        return false;
    }
    info->add(world_.registry(), entity);
    ++added_;
    return true;
}

bool SceneEditing::removeComponent(Entity entity, std::string_view component, std::string *error) {
    const ComponentInfo *info = componentFor(entity, component, error);
    if (!info) {
        return false;
    }
    if (info->name == "Id") {
        fail(error, "the Id of an entity cannot be removed");
        return false;
    }
    if (!info->has(world_.registry(), entity)) {
        fail(error, "the entity has no '" + info->name + "'");
        return false;
    }
    info->remove(world_.registry(), entity);
    ++removed_;
    return true;
}

void SceneEditing::publishStats(FrameStats &stats) const {
    stats.setCounter("editor.edits", edits_);
    stats.setCounter("editor.edits.refused", refused_);
    stats.setCounter("editor.entities.created", created_);
    stats.setCounter("editor.entities.destroyed", destroyed_);
    stats.setCounter("editor.components.added", added_);
    stats.setCounter("editor.components.removed", removed_);
    stats.setCounter("editor.entities.reparented", reparented_);
}

} // namespace stok::editor
